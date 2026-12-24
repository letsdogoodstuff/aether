// Visible geometry, as far as it is opaque.
import common;
import brdf;
import geometry;

struct Params { Geometry geometry; }
ParameterBlock<Params> params;

[shader("vertex")]
Varyings transform(uint vertex : SV_VertexID, uint number : SV_InstanceID, uint first : SV_StartInstanceLocation) { return place(params.geometry, vertex, first + number); }

struct Targets
{
    uint2 normal : SV_Target0;     // packed normal, instance + 1
    float4 albedo : SV_Target1;
    float4 surface : SV_Target2;   // roughness, metallic, occlusion from a texture, how far the normal turns (pack_turns)
    float4 emissive : SV_Target3;  // times exposure
    float2 motion : SV_Target4;    // to the previous position, in pixels, y down
}

Targets shade(Varyings i, Material m, float3 tint)
{
    Targets o;
    Look l = look(params.geometry, i, m, tint);
    o.normal = uint2(pack_normal(l.normal), i.instance + 1);
    o.albedo = float4(l.base, 1);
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
