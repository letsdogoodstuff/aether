// The scene as rays see it: tracing, the surface at a hit, and its material at a constant cost of three index fetches, one
// geometry, one instance, one material and at most three texture reads. Filled by aether::radiance::RtScene, whose
// header explains the units; the structs match rt_scene/src/gpu.h.
//
// Put an RtScene in the parameter block (RtSceneView in C++). A pipeline that calls rt_closest or rt_any must be created with
// RtScene::intersection().
module rt_scene;
import aether.trace;
import aether.trace_alpha;
import clear_water;

static const float kPi = 3.14159265358979;
public static const uint kRtNone = 0xFFFFFFFF;

public struct RtInstance
{
    public float4 world[3];     // rows, object to world
    public float4 previous[3];  // at the previous update
    public uint first_geometry; // + RtHit.geometry: into RtScene.geometries
    public uint flags;          // 1: in use
    public uint generation;     // differs when the slot has been given to another instance
    public uint pad;
}
public struct RtGeometry  // one per instance and geometry
{
    public DescriptorHandle<StructuredBuffer<uint>> data;  // the mesh: positions, attributes, indices
    public uint indices;         // word offsets into data
    public uint positions;       // 3 floats per vertex
    public uint attributes;      // packed normal, uv
    public uint material;
    public uint first_emissive;  // + primitive: into RtScene.emissive, or kRtNone
    public uint previous;        // positions at the previous update; the same as `positions` if nothing bends the mesh
}
public struct RtMaterial
{
    public float4 base_color;  // w: opacity
    public float4 emissive;    // nits. w: mean luminance of what it sends out, so times the opacity
    public float roughness, metallic, specular, alpha_cutoff;
    public float4 uv_u;        // rows of the uv transform. w: half the log2 of the texel count of the base color texture
    public float4 uv_v;        // w: the same for the surface texture
    public DescriptorHandle<Texture2D<float4>> base_color_texture, surface_texture, emissive_texture;
    public DescriptorHandle<SamplerState> sampler;
    public uint flags;         // 1, 2, 4: has a base color, surface, emissive texture. 8: opaque. 16: emission is seen but lights nothing. 32: emission uses vertex colour
    public float emissive_texels;  // as uv_u.w
    public float clear_depth;  // metres, 0: no water, see RtMaterial in rt_scene.h
    public uint pad;
}
public static const uint kRtDirectional = 0, kRtPoint = 1, kRtSpot = 2, kRtRect = 3;
public struct RtLight
{
    public float4 position;   // w: distance at which it ends, 0: never
    public float4 direction;  // the way it shines. w: radius in metres, or angular radius if directional
    public float4 color;      // times lux (directional), candela (point, spot) or nits (rect)
    public float4 right;      // rect: half its width. w: cosine of the outer angle (spot)
    public float4 up;         // rect: half its height. w: 1 / (cosine inner - cosine outer)
    public uint type;
    public uint casts_shadows;
    public uint two_sided;
    public uint camera_visible;
    public DescriptorHandle<Texture2D<float4>> pattern;  // as in Light
    public DescriptorHandle<SamplerState> pattern_sampler;
}
// Triangles of instances whose material emits, in world space, with an alias table for picking one: a geometry by the root of its power, a triangle in it by area.
public struct RtEmissive
{
    public float4 origin;  // w: area
    public float4 edge1;   // w: probability of keeping this entry rather than `alias`
    public float4 edge2;   // w: how likely a square metre here is picked, the same for the whole geometry
    public float4 radiance;  // the untextured mean, nits
    public uint alias;
    public uint instance;
    public uint geometry;
    public uint primitive;
}
public static const uint kRtAdded = 0, kRtRemoved = 1, kRtMoved = 2, kRtDeformed = 3, kRtMaterialChanged = 4, kRtLightChanged = 5;
public struct RtChange
{
    public float4 low, high;  // world space
    public uint kind;
    public uint slot;
    public uint2 pad;
}
public struct RtSkyTexel { public float keep; public uint alias; public float density; public uint pad; }  // per unit of (u, v)

public static const uint kRtSkyNone = 0, kRtSkyUniform = 1, kRtSkyPanorama = 2;
public static const uint kRtNoSkyTable = 8;  // in RtScene.flags: the panorama is the caller's texture, see RtSky::handle
public struct RtScene
{
    public RaytracingAccelerationStructure tlas;
    public IntersectionTable table;
    public StructuredBuffer<RtInstance> instances;    // by RtHit.instance
    public StructuredBuffer<RtGeometry> geometries;
    public StructuredBuffer<RtMaterial> materials;
    public StructuredBuffer<RtLight> lights;          // directional ones first
    public StructuredBuffer<RtEmissive> emissive;
    public StructuredBuffer<RtChange> changes;
    public Texture2D<float4> sky;
    public SamplerState sky_sampler;
    public StructuredBuffer<RtSkyTexel> sky_table;
    public DescriptorHandle<StructuredBuffer<uint>> colors;  // by geometry where the vertex colours are (0: none), then those
    public float4 sky_radiance;
    public uint sky_kind, sky_width, sky_height, frame;
    public uint instance_slots, light_count, emissive_count, change_count;
    public float emissive_power;
    public uint flags;  // 1: everything changed, 2: a distant light changed, 4: some geometry needs alpha tests, 8: kRtNoSkyTable, 16: has vertex colours, 32: has water
    public float sky_diffuse;  // see rt_sky_diffuse
    public uint pad;
}

// ---- Tracing. `t` is negative without a hit. Alpha-tested and partly transparent surfaces are resolved inside.

public static const uint kRtMaskShadow = 1, kRtMaskVisible = 2, kRtMaskCamera = 8, kRtMaskWater = 16;  // camera: primary rays; water: only that, see rt_closest_wet
public typealias RtHit = Hit;
public RtHit rt_closest(RtScene scene, Ray ray, uint mask = kRtMaskVisible)
{
    __target_switch
    {
    case metal: return trace_closest_alpha(scene.tlas, scene.table, ray, mask);
    default: return trace_tested(scene.tlas, SceneAlpha(scene), ray, mask, false);
    }
}
public bool rt_any(RtScene scene, Ray ray, uint mask = kRtMaskShadow)
{
    __target_switch
    {
    case metal: return trace_any_alpha(scene.tlas, scene.table, ray, mask);
    default: return trace_tested(scene.tlas, SceneAlpha(scene), ray, mask, true).valid();
    }
}
// Every triangle counts as solid. For devices without intersection functions, and for coarse rays.
public RtHit rt_closest_opaque(RtScene scene, Ray ray, uint mask = kRtMaskVisible) { return trace_closest(scene.tlas, ray, mask); }
public bool rt_any_opaque(RtScene scene, Ray ray, uint mask = kRtMaskShadow) { return trace_any(scene.tlas, ray, mask); }

// A start point just outside the surface on the side of `normal`, which must be the geometric normal turned to the side the ray
// leaves to; t_min can then be 0. The step must exceed the rounding errors of the position and of the intersection test.
// Those grow with the largest coordinate and with the size of the triangle (RtSurface.extent), not with the coordinate along
// the normal: stepping by the latter, as is often done, made a 120 m wide floor at y = -0.05 lose 9% of its skylight to
// itself, and a 2 km wide one 21%.
public float3 rt_offset(float3 position, float3 normal, float extent)
{
    float3 size = abs(position);
    return position + normal * (max(max(size.x, max(size.y, size.z)), 1) / 65536 + extent / 2097152);
}
public float3 rt_offset(RtSurface s) { return rt_offset(s.position, s.geometric_normal, s.extent); }

// ---- The surface at a hit

public struct RtSurface
{
    public float3 position;           // world space, on the triangle
    public float3 previous_position;  // of the same point at the previous update
    public float3 geometric_normal;   // unit length, on the side the ray came from
    public float3 normal;             // interpolated, unit length, on the same side
    public float2 uv;
    public float4 color;              // the vertex colour, linear; 1 without
    public float uv_density;          // uv area per world area
    public float extent;              // metres, about the triangle's longest edge; for rt_offset
    public uint material;             // into RtScene.materials
    public uint first_emissive;
    public bool front;                // the ray met the counter-clockwise side
}

public float3 rt_transform_point(float4 rows[3], float3 p)
{
    float4 v = float4(p, 1);
    return float3(dot(rows[0], v), dot(rows[1], v), dot(rows[2], v));
}
public float3 rt_transform_vector(float4 rows[3], float3 v) { return float3(dot(rows[0].xyz, v), dot(rows[1].xyz, v), dot(rows[2].xyz, v)); }
// By the cofactor matrix, which handles non-uniform and mirrored scale. Not normalised.
public float3 rt_transform_normal(float4 rows[3], float3 n)
{
    float3 a = float3(rows[0].x, rows[1].x, rows[2].x), b = float3(rows[0].y, rows[1].y, rows[2].y), c = float3(rows[0].z, rows[1].z, rows[2].z);
    float3 bc = cross(b, c);
    float3 v = bc * n.x + cross(c, a) * n.y + cross(a, b) * n.z;
    return dot(a, bc) < 0 ? -v : v;
}
float3 unpack_normal(uint v)
{
    float2 e = (float2(v & 0xFFFF, v >> 16) - 32768.0) / 32767.0;
    float3 n = float3(e, 1 - abs(e.x) - abs(e.y));
    float t = saturate(-n.z);
    n.xy += float2(n.x >= 0 ? -t : t, n.y >= 0 ? -t : t);
    return n;
}
float3 fetch3(StructuredBuffer<uint> data, uint at) { return asfloat(uint3(data[at], data[at + 1], data[at + 2])); }

// The colour of a point of a triangle: `ref` as pack_colors() in rt_scene.h returns it, `indices` those of its vertices.
// No buffer goes to a function as such: Slang 2026.24.2 stops at that with "unknown address space".
[ForceInline]
float4 point_color(RtScene scene, uint geometry, uint primitive, float2 barycentrics)
{
    StructuredBuffer<uint> colors = nonuniform(scene.colors);
    uint ref = colors[geometry];
    if (ref == 0) return 1;
    RtGeometry g = scene.geometries[geometry];
    StructuredBuffer<uint> data = nonuniform(g.data);
    uint first = g.indices + primitive * 3;
    float3 w = float3(1 - barycentrics.x - barycentrics.y, barycentrics);
    float4 sum = 0;
    for (uint k = 0; k < 3; ++k)
    {
        uint vertex = data[first + k];
        if ((ref & 1) != 0)
        {
            uint at = (ref >> 1) + vertex * 2;
            uint a = colors[at], b = colors[at + 1];
            sum += w[k] * float4(a & 0xFFFF, a >> 16, b & 0xFFFF, b >> 16) / 65535.0;
        }
        else
        {
            uint v = colors[(ref >> 1) + vertex];
            sum += w[k] * float4(v & 0xFF, v >> 8 & 0xFF, v >> 16 & 0xFF, v >> 24) / 255.0;
        }
    }
    return sum;
}
public float4 rt_point_color(RtScene scene, uint geometry, uint primitive, float2 barycentrics) { return point_color(scene, geometry, primitive, barycentrics); }

public RtSurface rt_surface(RtScene scene, RtHit hit, float3 ray_direction)
{
    RtInstance instance = scene.instances[hit.instance];
    RtGeometry g = scene.geometries[instance.first_geometry + hit.geometry];
    StructuredBuffer<uint> data = nonuniform(g.data);
    uint first = g.indices + hit.primitive * 3;
    uint3 v = uint3(data[first], data[first + 1], data[first + 2]) * 3;
    float3 w = float3(1 - hit.barycentrics.x - hit.barycentrics.y, hit.barycentrics);

    float3 p0 = fetch3(data, g.positions + v.x);
    float3 e1 = fetch3(data, g.positions + v.y) - p0, e2 = fetch3(data, g.positions + v.z) - p0;
    float3 local = p0 + e1 * w.y + e2 * w.z;
    uint3 a0 = uint3(data[g.attributes + v.x], data[g.attributes + v.x + 1], data[g.attributes + v.x + 2]);
    uint3 a1 = uint3(data[g.attributes + v.y], data[g.attributes + v.y + 1], data[g.attributes + v.y + 2]);
    uint3 a2 = uint3(data[g.attributes + v.z], data[g.attributes + v.z + 1], data[g.attributes + v.z + 2]);
    float2 uv0 = asfloat(a0.yz), uv1 = asfloat(a1.yz) - uv0, uv2 = asfloat(a2.yz) - uv0;

    RtSurface s;
    s.position = rt_transform_point(instance.world, local);
    float3 before = local;
    if (g.previous != g.positions) before = fetch3(data, g.previous + v.x) * w.x + fetch3(data, g.previous + v.y) * w.y + fetch3(data, g.previous + v.z) * w.z;
    s.previous_position = rt_transform_point(instance.previous, before);
    // Twice the triangle's area in world space, as a vector.
    float3 face = rt_transform_normal(instance.world, cross(e1, e2));
    float twice = length(face);
    s.geometric_normal = face / max(twice, 1e-30);
    s.front = dot(s.geometric_normal, ray_direction) <= 0;
    if (!s.front) s.geometric_normal = -s.geometric_normal;
    // Octahedral normals have unit L1 length, so bring them to unit length before weighting.
    float3 n = normalize(unpack_normal(a0.x)) * w.x + normalize(unpack_normal(a1.x)) * w.y + normalize(unpack_normal(a2.x)) * w.z;
    n = rt_transform_normal(instance.world, n);
    float l = length(n);
    n = l > 1e-20 ? n / l : s.geometric_normal;
    s.normal = dot(n, s.geometric_normal) < 0 ? -n : n;
    s.uv = uv0 + uv1 * w.y + uv2 * w.z;
    s.color = 1;
    if ((scene.flags & 16) != 0) s.color = point_color(scene, instance.first_geometry + hit.geometry, hit.primitive, hit.barycentrics);
    s.uv_density = abs(uv1.x * uv2.y - uv1.y * uv2.x) / max(twice, 1e-30);
    float3 w1 = rt_transform_vector(instance.world, e1), w2 = rt_transform_vector(instance.world, e2);
    s.extent = sqrt(max(dot(w1, w1), max(dot(w2, w2), dot(w2 - w1, w2 - w1))));
    s.material = g.material;
    s.first_emissive = g.first_emissive;
    return s;
}

// ---- Material

public struct RtHitMaterial
{
    public float3 base_color;
    public float opacity;
    public float3 emissive;  // nits
    public float roughness;
    public float metallic;
    public float specular;
    public float3 emission_filter;  // keep even when off, so a switch can be evaluated in both states
    public bool only_seen;   // the emission: by the eye and in reflections, but it is no light for diffuse surfaces
}

// Ray cones (Akenine-Moeller et al., Ray Tracing Gems, chapter 20): how wide the bundle a ray stands for has become.
public struct RtCone
{
    public float width;   // metres, at the ray's origin
    public float spread;  // radians
    public RtCone at(float t) { return { width + spread * t, spread }; }
    // After a reflection by a surface of this perceptual roughness the bundle widens to about the lobe.
    public RtCone reflected(float roughness) { return { width, max(spread, roughness * roughness) }; }
}

// `width` of the cone at the hit chooses the mips; 0 reads the finest one. `facing` is |cos| between the ray and the normal.
public RtHitMaterial rt_material(RtScene scene, RtSurface s, float width = 0, float facing = 1)
{
    RtMaterial m = scene.materials[s.material];
    RtHitMaterial o = { m.base_color.rgb, m.base_color.a, m.emissive.rgb, m.roughness, m.metallic, m.specular, 1, (m.flags & 16) != 0 };
    if ((m.flags & 32) != 0)
    {
        o.emission_filter = s.color.rgb;
        o.emissive *= s.color.rgb;
    }
    o.base_color *= s.color.rgb;
    if ((m.flags & 8) == 0) o.opacity *= s.color.a;
    if ((m.flags & 7) == 0) return o;
    float2 uv = float2(dot(m.uv_u.xyz, float3(s.uv, 1)), dot(m.uv_v.xyz, float3(s.uv, 1)));
    float stretch = abs(m.uv_u.x * m.uv_v.y - m.uv_u.y * m.uv_v.x);
    float level = 0.5 * log2(max(s.uv_density * stretch, 1e-30)) + log2(max(width, 1e-30) / max(facing, 0.05));
    // Handles must be converted right here: passing one to a function crashes Slang 2026.24.2 in extern functions.
    SamplerState sampler = nonuniform(m.sampler);
    if ((m.flags & 1) != 0)
    {
        Texture2D<float4> t = nonuniform(m.base_color_texture);
        float4 v = t.SampleLevel(sampler, uv, max(level + m.uv_u.w, 0));
        o.base_color *= v.rgb;
        o.opacity *= v.a;
    }
    if ((m.flags & 2) != 0)
    {
        Texture2D<float4> t = nonuniform(m.surface_texture);
        float4 v = t.SampleLevel(sampler, uv, max(level + m.uv_v.w, 0));
        o.roughness *= v.g;
        o.metallic *= v.b;
    }
    if ((m.flags & 4) != 0)
    {
        Texture2D<float4> t = nonuniform(m.emissive_texture);
        float3 texel = t.SampleLevel(sampler, uv, max(level + m.emissive_texels, 0)).rgb;
        o.emissive *= texel;
        o.emission_filter *= texel;
    }
    return o;
}

// ---- Alpha tests during traversal

uint hash(uint v)
{
    v = v * 747796405u + 2891336453u;
    v = (v >> (v >> 28) + 4 ^ v) * 277803737u;
    return v >> 22 ^ v;
}

[ForceInline]
float alpha_opacity(RtGeometry g, RtMaterial m, uint primitive, float2 barycentrics, float vertex_alpha)
{
    float opacity = m.base_color.a * vertex_alpha;
    if ((m.flags & 1) != 0)
    {
        StructuredBuffer<uint> data = nonuniform(g.data);
        uint first = g.indices + primitive * 3;
        uint3 v = uint3(data[first], data[first + 1], data[first + 2]) * 3 + g.attributes + 1;
        float2 uv0 = asfloat(uint2(data[v.x], data[v.x + 1])), uv1 = asfloat(uint2(data[v.y], data[v.y + 1])), uv2 = asfloat(uint2(data[v.z], data[v.z + 1]));
        float2 uv = uv0 + (uv1 - uv0) * barycentrics.x + (uv2 - uv0) * barycentrics.y;
        uv = float2(dot(m.uv_u.xyz, float3(uv, 1)), dot(m.uv_v.xyz, float3(uv, 1)));
        Texture2D<float4> t = nonuniform(m.base_color_texture);
        SamplerState sampler = nonuniform(m.sampler);
        opacity *= t.SampleLevel(sampler, uv, 0).a;
    }
    return opacity;
}
// The share of the rays that this point stops, on average. Of its own light it sends out the same share.
public float rt_coverage(RtScene scene, uint geometry, RtMaterial m, uint primitive, float2 barycentrics)
{
    if ((m.flags & 8) != 0) return 1;
    RtGeometry g = scene.geometries[geometry];
    float a = (scene.flags & 16) != 0 ? point_color(scene, geometry, primitive, barycentrics).a : 1;
    float opacity = alpha_opacity(g, m, primitive, barycentrics, a);
    return m.alpha_cutoff >= 0 ? float(opacity >= m.alpha_cutoff) : saturate(opacity);
}
// The low bits of the hit point are as good as random between rays that differ at all.
[ForceInline]
float alpha_threshold(uint instance, uint primitive, float2 barycentrics)
{
    uint h = hash(asuint(barycentrics.x) + hash(asuint(barycentrics.y) + hash(primitive + hash(instance))));
    return (h >> 8) / 16777216.0;
}

#ifndef AETHER_NO_POINTERS  // HLSL has none, and Slang 2026.24.2 stops there at any exported function that takes one
struct AlphaTables { RtInstance* instances; RtGeometry* geometries; RtMaterial* materials; uint* colors; }

export __extern_cpp bool aether_alpha_accept(uint instance, uint geometry, uint primitive, float2 barycentrics, uint* args)
{
    // Inlined by force: the intersection function that calls this may not make calls of its own, since its pipeline has Metal's
    // default call stack depth of 1. Left to the compiler this became a call, and shader validation crashed reporting an error.
    __target_switch
    {
    case metal: __requirePrelude("__attribute__((always_inline)) bool aether_alpha_accept(uint instance, uint geometry, uint primitive, metal::float2 barycentrics, device uint* args);");
    default: break;
    }
    AlphaTables* tables = (AlphaTables*)args;
    uint at = tables.instances[instance].first_geometry + geometry;
    RtGeometry g = tables.geometries[at];
    RtMaterial m = tables.materials[g.material];
    if ((m.flags & 8) != 0) return true;
    float a = 1;
    if (tables.colors != nullptr && tables.colors[at] != 0)
    {
        // As point_color, by pointer: this function may make no calls and takes no handles.
        uint ref = tables.colors[at];
        StructuredBuffer<uint> data = nonuniform(g.data);
        uint first = g.indices + primitive * 3;
        uint3 v = uint3(data[first], data[first + 1], data[first + 2]);
        float3 w = float3(1 - barycentrics.x - barycentrics.y, barycentrics);
        a = 0;
        for (uint k = 0; k < 3; ++k)
            a += w[k] * ((ref & 1) != 0 ? (tables.colors[(ref >> 1) + v[k] * 2 + 1] >> 16) / 65535.0 : (tables.colors[(ref >> 1) + v[k]] >> 24) / 255.0);
    }
    float opacity = alpha_opacity(g, m, primitive, barycentrics, a);
    if (m.alpha_cutoff >= 0) return opacity >= m.alpha_cutoff;
    return alpha_threshold(instance, primitive, barycentrics) < opacity;
}
#endif

struct SceneAlpha : AlphaTest  // the same without pointers, for trace_tested
{
    RtScene scene;
    __init(RtScene s) { scene = s; }
    bool accept(uint instance, uint geometry, uint primitive, float2 barycentrics)
    {
        uint at = scene.instances[instance].first_geometry + geometry;
        RtGeometry g = scene.geometries[at];
        RtMaterial m = scene.materials[g.material];
        if ((m.flags & 8) != 0) return true;
        float a = (scene.flags & 16) != 0 ? point_color(scene, at, primitive, barycentrics).a : 1;
        float opacity = alpha_opacity(g, m, primitive, barycentrics, a);
        return m.alpha_cutoff >= 0 ? opacity >= m.alpha_cutoff : alpha_threshold(instance, primitive, barycentrics) < opacity;
    }
}

// ---- Clear water

// A ray through clear water finds what the eye sees there: what lies below, dimmed by the way through the water, and the color of the water
// itself. It takes one of the two, by chance, and `share` makes up for it on average. Rays that know nothing of water pass it as if it
// were not there, as the sun does.
// With NO_WATER all of this is left out, for scenes that have no water: the mere code made the passes slower. See wet_programs in engine/render/CMakeLists.txt.
public struct RtWetHit
{
    public RtHit hit;         // what lies behind, or the surface of the water
    public float3 share;      // factor on the light that comes from there
    public float3 own;        // factor on the base color there: water that is not deep has less of its own. 1 on all else
    public float3 direction;  // of the ray, or where it goes after the water mirrors it
    public float behind;      // distance to what lies behind the water. Negative: nothing
    public bool water;        // `hit` is its surface, seen from above
    public bool chosen;       // by chance: another ray may find something else in this direction
}
static const float kStopsBelow = 0.3;  // of the light that comes from below the surface. The eye never sees from there how deep it is
public static const float kWaterMirrors = 0.02;  // head-on, as kWaterF0

// The surface of the water that the ray meets first, if any before `far` (negative: nothing lies behind).
struct Water
{
    RtHit hit;
    bool below;      // the ray comes from there
    float3 tint;     // what the water lets through of the light from `far`
    float mirrors;   // the share of the light that its surface mirrors
    float3 normal;
    float pick;      // a random number
}
Water water_before(RtScene scene, Ray ray, float far)
{
    Water w = { { -1, 0, 0, 0, 0 }, false, 1, 0, 0, 0 };
#ifndef NO_WATER
    if ((scene.flags & 32) == 0) return w;
    if (far >= 0) ray.t_max = far;
    w.hit = rt_closest(scene, ray, kRtMaskWater);
    if (!w.hit.valid()) return w;
    RtSurface s = rt_surface(scene, w.hit, ray.direction);
    RtMaterial m = scene.materials[s.material];
    w.pick = alpha_threshold(w.hit.instance ^ 0x5BD1E995, w.hit.primitive, w.hit.barycentrics);
    w.below = !s.front;
    w.tint = far >= 0 ? through_water(m.base_color.rgb * s.color.rgb, m.clear_depth, far - w.hit.t) : 0;
    w.normal = s.normal;
    float flat = 1 - saturate(abs(dot(s.normal, ray.direction)));
    w.mirrors = lerp(kWaterMirrors, 1, flat * flat * flat * flat * flat);
#endif
    return w;
}
// `shows_sky`: the water mirrors the open sky, which some of the rays then find. For those who take light evenly from all sides where a ray
// ends: the sun's mirror image would so light everything around. All others follow by themselves what the surface mirrors.
public RtWetHit rt_closest_wet(RtScene scene, Ray ray, bool shows_sky, uint mask = kRtMaskVisible)
{
    RtHit hit = rt_closest(scene, ray, mask);
    RtWetHit o = { hit, 1, 1, ray.direction, hit.t, false, false };
    Water w = water_before(scene, ray, hit.t);
    if (!w.hit.valid()) return o;
    o.chosen = true;
    if (w.below)
    {
        if (w.pick < kStopsBelow) o.hit = w.hit;
        return o;
    }
    float clearest = max(w.tint.r, max(w.tint.g, w.tint.b)), chance = clearest * (1 - w.mirrors);
    if (w.pick < chance) o.share = w.tint / clearest;
    else if (shows_sky && w.pick < chance + w.mirrors)
    {
        o.hit.t = -1;
        o.direction = reflect(ray.direction, w.normal);
    }
    else
    {
        o.hit = w.hit;
        o.own = 1 - w.tint;
        o.share = 1 / (shows_sky ? 1 - clearest : 1 - chance);
        o.water = true;
    }
    return o;
}
// What the water lets through on the way to a point that is not the water's surface, on average as rt_closest_wet has it. Not for lamps
// and the sun, which light the ground below water as if it were dry.
public float3 rt_through_water(RtScene scene, Ray ray, bool endless)
{
    Water w = water_before(scene, ray, endless ? -1 : ray.t_max);
    return !w.hit.valid() ? 1 : w.below ? 1 - kStopsBelow : w.tint * (1 - w.mirrors);
}

// ---- Sky

public float2 rt_sky_uv(float3 d) { return float2(atan2(d.x, -d.z) / (2 * kPi) + 0.5, acos(clamp(d.y, -1, 1)) / kPi); }
public float3 rt_sky_direction(float2 uv)
{
    float phi = (uv.x - 0.5) * 2 * kPi, theta = uv.y * kPi;
    return float3(sin(theta) * sin(phi), cos(theta), -sin(theta) * cos(phi));
}
// Radiance from a direction, in nits, without the directional lights.
public float3 rt_sky(RtScene scene, float3 direction)
{
    if (scene.sky_kind == kRtSkyNone) return 0;
    if (scene.sky_kind == kRtSkyUniform) return scene.sky_radiance.rgb;
    float2 uv = rt_sky_uv(direction);
    uv.y = clamp(uv.y, 0.5 / scene.sky_height, 1 - 0.5 / scene.sky_height);  // the sampler repeats, but the poles do not meet
    return scene.sky.SampleLevel(scene.sky_sampler, uv, 0).rgb * scene.sky_radiance.rgb;
}
// The part of it that counts where a surface scatters it. What reflects like a mirror, sharp or soft, shows rt_sky.
public float3 rt_sky_diffuse(RtScene scene, float3 direction) { return rt_sky(scene, direction) * scene.sky_diffuse; }
