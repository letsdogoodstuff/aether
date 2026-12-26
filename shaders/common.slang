// Data shared by the CPU and all passes, and small helpers. The structs match engine/render/src/gpu_types.h.
// Members are four components wide or scalars in groups of four, so that every backend lays them out alike.
module common;

public static const float kPi = 3.14159265358979;

public struct Frame
{
    public float4x4 clip_from_world;           // with jitter
    public float4x4 clip_from_world_still;     // without
    public float4x4 previous_clip_from_world;  // without
    public float4 eye;      // w: 1 for an orthographic camera
    public float4 forward;  // w: near plane
    public float4 right;    // half the image's width at distance 1, or half its width if orthographic. w: far plane
    public float4 up;
    public uint2 size;
    public float2 jitter;   // sample position relative to the pixel centre, in pixels, y down
    public float exposure;  // stored color = luminance in nits * exposure
    public uint index;      // of the accumulated frame
    public uint light_count;
    public uint flags;

    public bool orthographic() { return eye.w != 0; }
    // Distance along the viewing direction. Depth is reversed: 1 at the near plane, 0 at the far plane.
    public float distance(float depth)
    {
        float n = forward.w, f = right.w;
        return orthographic() ? f - depth * (f - n) : n * f / (n + depth * (f - n));
    }
    // Where the image point (in pixels, y down) at that distance lies.
    public float3 position(float2 point, float along)
    {
        float2 p = float2(point.x / size.x * 2 - 1, 1 - point.y / size.y * 2);
        float3 across = right.xyz * p.x + up.xyz * p.y;
        return eye.xyz + forward.xyz * along + across * (orthographic() ? 1 : along);
    }
    public float3 view_direction(float2 point)  // from the eye, not normalised
    {
        float2 p = float2(point.x / size.x * 2 - 1, 1 - point.y / size.y * 2);
        return orthographic() ? forward.xyz : forward.xyz + right.xyz * p.x + up.xyz * p.y;
    }
    public float2 sample_point(uint2 pixel) { return float2(pixel) + 0.5 + jitter; }
}

public struct Instance
{
    public float4 world[3];     // rows of the object-to-world transform
    public float4 previous[3];
    public uint material;
    public uint base_vertex;
    public uint posed;        // figures: where their vertices are, see vertices.slang
    public uint posed_count;  // 0: this is none
    public uint color;        // where the mesh's vertex colours are in MeshVertices.colors, see vertices.slang; 0: none
    public uint flags;        // 1: only the camera sees it
    public uint2 pad;
}

// Each value is a factor of its texture, if there is one.
public struct Material
{
    public float4 base_color;  // w: opacity
    public float4 emissive;    // nits. w: alpha cutoff, or negative
    public float roughness;
    public float metallic;
    public float normal_scale;
    public float occlusion_strength;
    public float4 uv_u[5], uv_v[5];  // rows of the uv transform of each texture
    public uint flags;         // 1 << kMaterial*
    public float clear_depth;  // above 0: water, see water.slang
    public float wave_height;
    public float foam;
    public float flow;         // metres per second, towards rising v; down where it is steep
    public uint layer_first, layer_count;  // of a material with layers of ground, into gbuffer.slang's `layers`; count 0: none
    public float border;                   // how ragged their borders are
    public DescriptorHandle<Texture2D<float4>> base_color_texture, surface_texture, normal_texture, emissive_texture, occlusion_texture;
    public DescriptorHandle<SamplerState> base_color_sampler, surface_sampler, normal_sampler, emissive_sampler, occlusion_sampler;

    public bool has(uint bit) { return (flags >> bit & 1) != 0; }
    public float2 uv(uint texture, float2 at) { return float2(dot(uv_u[texture].xyz, float3(at, 1)), dot(uv_v[texture].xyz, float3(at, 1))); }  // kMaterialBase to kMaterialOcclusion
}
// The first five: has that texture.
public static const uint kMaterialBase = 0, kMaterialSurface = 1, kMaterialNormal = 2, kMaterialEmissive = 3, kMaterialOcclusion = 4, kMaterialReadsAlpha = 5, kMaterialTiles = 6;

public static const uint kDirectional = 0, kPoint = 1, kSpot = 2, kRect = 3;
public struct Light
{
    public float4 position;   // w: distance at which it ends
    public float4 direction;  // the way it shines. w: radius in metres, or angular radius if directional
    public float4 color;      // times lux (directional), candela (point, spot) or nits (rect)
    public float4 right;      // rect: half its width. w: cosine of the outer angle (spot)
    public float4 up;         // rect: half its height. w: 1 / (cosine inner - cosine outer)
    public uint type;
    public uint casts_shadows;
    public uint two_sided;
    public uint shadow;       // first shadow view, or ~0
    public DescriptorHandle<Texture2D<float4>> pattern;  // point and spot with two_sided: the picture it throws; right and up are then its axes
    public DescriptorHandle<SamplerState> pattern_sampler;
}


public float3 transform_point(float4 rows[3], float3 p)
{
    float4 v = float4(p, 1);
    return float3(dot(rows[0], v), dot(rows[1], v), dot(rows[2], v));
}
// By the cofactor matrix, which handles non-uniform and mirrored scale.
public float3 transform_normal(float4 rows[3], float3 n)
{
    float3 a = float3(rows[0].x, rows[1].x, rows[2].x), b = float3(rows[0].y, rows[1].y, rows[2].y), c = float3(rows[0].z, rows[1].z, rows[2].z);
    float3 bc = cross(b, c);
    float3 v = bc * n.x + cross(c, a) * n.y + cross(a, b) * n.z;
    return dot(a, bc) < 0 ? -v : v;
}

public uint pack_normal(float3 n)
{
    n /= abs(n.x) + abs(n.y) + abs(n.z);
    float2 e = n.xy;
    if (n.z < 0) e = (1 - abs(n.yx)) * float2(n.x >= 0 ? 1 : -1, n.y >= 0 ? 1 : -1);
    uint2 q = uint2(int2(round(clamp(e, -1, 1) * 32767.0)) + 32768);
    return q.x | q.y << 16;
}
public float3 unpack_normal(uint v)
{
    float2 e = (float2(v & 0xFFFF, v >> 16) - 32768.0) / 32767.0;
    float3 n = float3(e, 1 - abs(e.x) - abs(e.y));
    float t = saturate(-n.z);
    n.xy += float2(n.x >= 0 ? -t : t, n.y >= 0 ? -t : t);
    return normalize(n);
}

public float luminance(float3 c) { return dot(c, float3(0.2126, 0.7152, 0.0722)); }
// Of light on the scale of the display, where a grey card is 0.18. Within what a screen can show, and never broken.
public float stops_from_grey(float3 c) { return clamp(log2(max(luminance(c), 1e-6) / 0.18), -8, 8); }

public uint hash(uint v)
{
    v = v * 747796405u + 2891336453u;
    v = (v >> (v >> 28) + 4 ^ v) * 277803737u;
    return v >> 22 ^ v;
}
// A low-discrepancy sequence over frames with a random start per pixel and dimension, so that averages of n frames
// converge faster than with independent samples.
public float2 sample_2d(uint2 pixel, uint dimension, uint frame)
{
    uint h = hash(pixel.x + hash(pixel.y + hash(dimension)));
    uint2 start = uint2(h, hash(h));
    // The R2 sequence in 32-bit fixed point: exact for any frame number.
    uint2 v = start + frame * uint2(3242174889u, 2447445414u);
    return float2(v >> 8) / 16777216.0;
}

// Any right-handed basis around a unit vector.
public void basis(float3 n, out float3 t, out float3 b)
{
    float s = n.z >= 0 ? 1.0 : -1.0;
    float a = -1 / (s + n.z), c = n.x * n.y * a;
    t = float3(1 + s * n.x * n.x * a, s * c, -s * n.x);
    b = float3(c, s + n.y * n.y * a, -n.y);
}
