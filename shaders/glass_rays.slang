// Surfaces that let light through, with ray-traced shadows. Needs Capability::ray_query.
import aether.trace;
import rt_scene;
import light_through;
import common;
import geometry;
import brdf;
import lights;
import glass_pass;

struct Params { RtScene scene; GlassInputs inputs; }
ParameterBlock<Params> params;

struct Rays : IVisibility
{
    float visible(Light light, uint number, Surface s, Path path, uint2 pixel)
    {
        float offset = 1e-3 + 2e-4 * length(s.position - params.inputs.geometry.frame.eye.xyz);
        Ray ray = { s.position + s.normal * offset, 0, path.direction, max(path.distance - 2 * offset, 0) };
        if ((params.scene.flags & 4) == 0) return rt_any_opaque(params.scene, ray) ? 0 : 1;
        return light_through(params.scene, ray);
    }
    bool costly() { return true; }
}

[shader("vertex")]
Tinted transform(uint vertex : SV_VertexID, uint number : SV_InstanceID, uint first : SV_StartInstanceLocation) { return place_tinted(params.inputs.geometry, vertex, first + number); }
// What is behind something opaque sends no rays: without this it is up to the driver, as the shader can discard.
[shader("fragment")][earlydepthstencil]
Layer glass(Tinted i) { Rays v; return draw_glass(params.inputs, i, v); }
