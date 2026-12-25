// The light of the sun and the lamps at a point where there is no surface: in the air, or on something too small to have sides.
module light_at_point;
import common;
import lights;

public struct Arriving
{
    public float3 light;      // in lux on a surface that faces it, before shadows
    public float3 direction;  // towards the light
    public float3 way;        // to a point of it, chosen by u
}

// `width`: half the size of the stretch of air that p stands for. Close to a lamp the light is that of all of it, on average.
public Arriving arriving(Light light, float3 p, float2 u, float width = 0)
{
    Arriving o = {};
    if (light.type == kDirectional)
    {
        float3 l = -light.direction.xyz, t, b;
        basis(l, t, b);
        float r = tan(min(light.direction.w, 1.5)) * sqrt(u.x), phi = 2 * kPi * u.y;
        o.light = light.color.rgb;
        if (light.two_sided != 0) o.light *= shaded(light, p);
        o.direction = l;
        o.way = normalize(l + t * (r * cos(phi)) + b * (r * sin(phi))) * 1e6;
        return o;
    }
    float3 to = light.position.xyz - p;
    float d2 = dot(to, to), range = light.position.w;
    if (d2 >= range * range) return o;
    float d = sqrt(d2);
    o.direction = to / max(d, 1e-6);
    o.light = light.color.rgb * range_window(d, range);
    if (light.type == kRect)
    {
        if (light.two_sided == 0 && dot(light.direction.xyz, to) >= 0) { o.light = 0; return o; }
        o.light *= kPi * rect_form_factor(p, o.direction, light.position.xyz, light.right.xyz, light.up.xyz);
        o.way = to + light.right.xyz * (u.x * 2 - 1) + light.up.xyz * (u.y * 2 - 1);
        return o;
    }
    float radius = light.direction.w;
    if (light.type == kSpot)
    {
        float t = saturate((dot(-o.direction, light.direction.xyz) - light.right.w) * light.up.w);
        o.light *= t * t * (3 - 2 * t);
    }
    o.light /= max(d2, max(radius * radius, 1e-6)) + width * width / 3;  // inside the source the falloff stops, as in lights.slang
    if (light.two_sided != 0) o.light *= thrown(light, -to);
    float3 t, b;
    basis(o.direction, t, b);
    float r = radius * sqrt(u.x), phi = 2 * kPi * u.y;
    o.way = to + t * (r * cos(phi)) + b * (r * sin(phi));
    return o;
}
