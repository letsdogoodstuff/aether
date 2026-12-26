// Surfaces that show their colour as it is (Material.unlit), and what stands behind everything (MeshRenderer.backdrop). No light, no
// air, no exposure and no tone curve comes to them, so they are not part of the picture of the light: they have a layer of their own,
// which the last step lays over the finished picture. rgb: the colour, linear, as the screen is to show it, times w, what it covers.
//   near, far: draw what is opaque, near into the depth, far where there is none. The picture of the light then has a hole there
//   pane:      draws over that, and over glass, what lets something through
// unlit_layer.slang goes on with it. See record_unlit in engine/render/src/renderer.cpp.
import common;
import geometry;
import tiles;

struct Params
{
    Geometry geometry;
    Texture2D<float4> glass;     // only `pane` reads these two, if has_glass
    Texture2D<uint4> nearest;    // of the glass: y is its distance, see glass_pass.slang
    uint has_glass, pad;
}
ParameterBlock<Params> params;

[shader("vertex")]
Tinted transform(uint vertex : SV_VertexID, uint number : SV_InstanceID, uint first : SV_StartInstanceLocation) { return place_tinted(params.geometry, vertex, first + number); }

// A backdrop lies around the eye, wherever that is, and infinitely far away.
float4 far_away(float4 rows[3], float3 p, float4x4 view)
{
    Frame frame = params.geometry.frame;
    float3 way = float3(dot(rows[0].xyz, p), dot(rows[1].xyz, p), dot(rows[2].xyz, p));
    float4 clip = frame.orthographic() ? mul(float4(frame.eye.xyz + way, 1), view) : mul(float4(way, 0), view);
    clip.z = 0;
    return clip;
}
[shader("vertex")]
Tinted transform_far(uint vertex : SV_VertexID, uint number : SV_InstanceID, uint first : SV_StartInstanceLocation)
{
    Tinted o = place_tinted(params.geometry, vertex, first + number);
    Frame frame = params.geometry.frame;
    Instance n = params.geometry.instances[o.at.instance];
    float3 p = params.geometry.vertices.position(n, vertex);
    o.at.position = far_away(n.world, p, frame.clip_from_world);
    o.at.clip = far_away(n.world, p, frame.clip_from_world_still);
    // An orthographic camera looks along parallel lines, so what is infinitely far moves only as it turns; that is left out.
    o.at.previous = frame.orthographic() ? o.at.clip : far_away(n.previous, params.geometry.vertices.previous(n, vertex, p), frame.previous_clip_from_world);
    return o;
}

float4 color_of(Tinted i)
{
    Geometry g = params.geometry;
    Material m = g.material(i.at);
    float opacity = m.base_color.a * g.alpha(i.at, m, i.color.a);
    float3 c = m.base_color.rgb * i.color.rgb;
    if (m.has(kMaterialBase)) { Texture2D<float4> t = nonuniform(m.base_color_texture); SamplerState s = nonuniform(m.base_color_sampler); c *= g.texel(t, s, m.uv(kMaterialBase, i.at.uv)).rgb; }
    if (m.has(kMaterialTiles)) c *= tiles_on(i.at.world, i.at.normal, ddx(i.at.world) * g.footprint, ddy(i.at.world) * g.footprint);
    if (opacity <= 0 || (m.emissive.w >= 0 && opacity < m.emissive.w)) discard;
    if (m.emissive.w >= 0) opacity = 1;
    return float4(saturate(c) * opacity, opacity);
}

struct Shown
{
    float4 color : SV_Target0;
    float4 hole : SV_Target1;   // goes into the emissive light: none, and w: how much of the light behind it is not seen
    float2 motion : SV_Target2;
}
[shader("fragment")]
Shown near(Tinted i)
{
    float4 c = color_of(i);
    return { c, float4(0, 0, 0, c.a), i.at.motion(params.geometry.frame.size) };
}

[shader("fragment")]
float4 pane(Tinted i) : SV_Target0
{
    float4 c = color_of(i);
    if (params.has_glass != 0)
    {
        Frame frame = params.geometry.frame;
        int3 at = int3(int2(i.at.position.xy), 0);
        float covers = params.glass.Load(at).a;
        if (covers > 0 && asfloat(params.nearest.Load(at).y) < dot(i.at.world - frame.eye.xyz, frame.forward.xyz)) c *= 1 - saturate(covers);
    }
    return c;
}
