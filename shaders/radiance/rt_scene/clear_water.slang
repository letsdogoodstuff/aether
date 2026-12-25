// What clear water does to light on its way through: one formula for the eye (water.slang) and for the rays of the GI (rt_scene.slang).
module clear_water;

// What passes a way through it. In the color that goes farthest, 2 % is left after clear_depth. What floats in the water sends all
// colors back alike, and the water itself takes some of them away. So the share that deep water sends back is what floats in it over
// both together, and a color goes less far by as much as deep water is darker in it. Shallows so are greener than deep blue water.
public float3 through_water(float3 deep, float clear_depth, float way)
{
    float3 share = deep / max(max(deep.r, max(deep.g, deep.b)), 1e-6);
    return exp(-3.912 / clear_depth * way / max(share, 0.05));
}
