// Sampling the sources of light in an RtScene, with the densities needed to combine it with sampling of the surface.
// Every density is per solid angle at the receiving point.
module rt_lights;
import rt_scene;
import lamp_picture;

static const float kPi = 3.14159265358979;
public static const float kRtFar = 1e6;  // the distance given for the sky and directional lights

public struct RtLightSample
{
    public float3 direction;  // from the point to the light, unit length
    public float distance;
    public float3 light;      // radiance divided by density. For sources without extent: irradiance at normal incidence
    public float density;     // 0: a source without extent, which no surface sample can meet
    public bool valid() { return any(light > 0); }
}

float luminance(float3 c) { return dot(c, float3(0.2126, 0.7152, 0.0722)); }
void basis(float3 n, out float3 t, out float3 b)
{
    float s = n.z >= 0 ? 1.0 : -1.0;
    float a = -1 / (s + n.z), c = n.x * n.y * a;
    t = float3(1 + s * n.x * n.x * a, s * c, -s * n.x);
    b = float3(c, s + n.y * n.y * a, -n.y);
}

// ---- Analytic lights

// A polished surface seen in a reflection must honour the same host
// highlight control as a surface in direct view.
public float specular_strength(RtLight light)
{
    return painted_lamp(light.type, light.two_sided, light.right.xyz) ? light.right.z : 1;
}

public float diffuse_bounce(RtLight light)
{
    return painted_lamp(light.type, light.two_sided, light.right.xyz) ? light.up.y : 1;
}

// A host light can have deliberately translucent shadows, including a
// smooth fade with camera distance. Carry that share to secondary hits.
public float blocked_share(RtLight light)
{
    return painted_lamp(light.type, light.two_sided, light.right.xyz) ? light.up.z : 0;
}

// The factors that do not depend on the point chosen on the source: the end of the range and the cone of a spot light.
float light_shape(RtLight light, float3 to)
{
    float shape = 1, d2 = dot(to, to), range = light.position.w;
    if (painted_lamp(light.type, light.two_sided, light.right.xyz))
    {
        if (d2 >= range * range) return 0;
        shape = painted_window(d2, range, light.direction.w, light.right.y);
        if (light.type == kRtSpot)
            shape *= painted_cone(dot(-to, light.direction.xyz) * rsqrt(max(d2, 1e-12)), light.right.w, light.up.x);
        return shape;
    }
    if (range > 0)
    {
        if (d2 >= range * range) return 0;
        shape = 1 - smoothstep(0.75, 1.0, sqrt(d2) / range);
    }
    if (light.type == kRtSpot)
    {
        float t = saturate((dot(-to, light.direction.xyz) / max(sqrt(d2), 1e-20) - light.right.w) * light.up.w);
        shape *= t * t * (3 - 2 * t);
    }
    return shape;
}
// 1 - cos of the half angle under which a sphere or disk with this sine appears, without cancellation.
float cap(float sine2) { return sine2 / (1 + sqrt(max(0, 1 - sine2))); }
float3 in_cap(float3 axis, float height, float2 u)
{
    float3 t, b;
    basis(axis, t, b);
    float down = height * u.x, r = sqrt(max(0, down * (2 - down))), phi = 2 * kPi * u.y;
    return normalize(t * (r * cos(phi)) + b * (r * sin(phi)) + axis * (1 - down));
}

// The picture of a point or spot lamp that has one, towards `p`; for a sun, what drifting clouds leave of it there.
float3 thrown(RtLight light, float3 p)
{
    if (light.type == kRtDirectional) return sun_shade(nonuniform(light.pattern), nonuniform(light.pattern_sampler), p, -light.direction.xyz, light.right, light.up.x);
    return lamp_picture(nonuniform(light.pattern), nonuniform(light.pattern_sampler), light.type == kRtSpot, p - light.position.xyz, light.right.xyz, light.up.xyz, light.direction.xyz, light.right.w, light.direction.w);
}
bool patterned(RtLight light) { return light.type != kRtRect && light.two_sided != 0; }

// One direction towards the light from `p`. The light does not test for occlusion or for the horizon of the surface.
public RtLightSample rt_sample_light(RtLight light, float3 p, float2 u)
{
    RtLightSample s = sample_shape(light, p, u);
    if (patterned(light)) s.light *= thrown(light, p);
    return s;
}
RtLightSample sample_shape(RtLight light, float3 p, float2 u)
{
    RtLightSample s = { float3(0, 0, 1), kRtFar, float3(0), 0 };
    if (light.type == kRtDirectional)
    {
        float sine = sin(light.direction.w);
        s.direction = -light.direction.xyz;
        s.light = light.color.rgb;
        if (sine <= 0) return s;
        float height = cap(sine * sine);
        s.direction = in_cap(s.direction, height, u);
        s.density = 1 / (2 * kPi * height);
        s.light = light.color.rgb / (kPi * sine * sine * s.density);
        return s;
    }
    float3 to = light.position.xyz - p;
    float shape = light_shape(light, to);
    if (shape <= 0) return s;
    if (light.type == kRtRect)
    {
        float3 at = to + light.right.xyz * (u.x * 2 - 1) + light.up.xyz * (u.y * 2 - 1);
        float d2 = dot(at, at);
        s.distance = sqrt(d2);
        s.direction = at / max(s.distance, 1e-20);
        float cosine = -dot(light.direction.xyz, s.direction);
        if (light.two_sided != 0) cosine = abs(cosine);
        if (cosine <= 1e-7) return s;
        s.density = d2 / (4 * length(cross(light.right.xyz, light.up.xyz)) * cosine);
        s.light = light.color.rgb * (shape / s.density);
        return s;
    }
    float d2 = dot(to, to), radius = light.direction.w, d = sqrt(d2);
    float3 axis = to / max(d, 1e-20);
    if (radius <= 0)
    {
        s.direction = axis;
        s.distance = d;
        s.light = light.color.rgb * (shape / max(d2, 1e-12));
        return s;
    }
    float3 radiance = light.color.rgb * (shape / (kPi * radius * radius));
    if (d <= radius)  // inside, the sphere glows all around: the irradiance equals that at its surface
    {
        float z = 1 - 2 * u.x, r = sqrt(max(0, 1 - z * z)), phi = 2 * kPi * u.y;
        s.direction = float3(r * cos(phi), r * sin(phi), z);
        float along = dot(to, s.direction);
        s.distance = along + sqrt(max(0, along * along - d2 + radius * radius));
        s.density = 1 / (4 * kPi);
    }
    else
    {
        float height = cap(radius * radius / d2);
        s.direction = in_cap(axis, height, u);
        float along = dot(to, s.direction);
        s.distance = along - sqrt(max(0, along * along - d2 + radius * radius));
        s.density = 1 / (2 * kPi * height);
    }
    s.light = radiance / s.density;
    return s;
}

// What a ray from `p` meets if nothing is in the way: distance (negative: misses the light, or it has no extent),
// radiance, and the density with which rt_sample_light chooses this direction.
public struct RtLightHit { public float distance; public float3 radiance; public float density; }
public RtLightHit rt_hit_light(RtLight light, float3 p, float3 direction)
{
    RtLightHit h = hit_shape(light, p, direction);
    if (h.distance > 0 && patterned(light)) h.radiance *= thrown(light, p);
    return h;
}
RtLightHit hit_shape(RtLight light, float3 p, float3 direction)
{
    RtLightHit h = { -1, float3(0), 0 };
    if (light.type == kRtDirectional)
    {
        float sine = sin(light.direction.w);
        if (sine <= 0) return h;
        float height = cap(sine * sine);
        float3 away = direction + light.direction.xyz;  // from the axis; its squared length is 2 (1 - cos)
        if (dot(away, away) > 2 * height) return h;
        h.distance = kRtFar;
        h.radiance = light.color.rgb / (kPi * sine * sine);
        h.density = 1 / (2 * kPi * height);
        return h;
    }
    float3 to = light.position.xyz - p;
    if (light.type == kRtRect)
    {
        float facing = -dot(light.direction.xyz, direction);
        if (light.two_sided != 0 ? abs(facing) <= 1e-7 : facing <= 1e-7) return h;
        float t = -dot(to, light.direction.xyz) / facing;
        if (t <= 0) return h;
        float3 q = direction * t - to;
        if (abs(dot(q, light.right.xyz)) > dot(light.right.xyz, light.right.xyz) || abs(dot(q, light.up.xyz)) > dot(light.up.xyz, light.up.xyz)) return h;
        float shape = light_shape(light, to);
        if (shape <= 0) return h;
        h.distance = t;
        h.radiance = light.color.rgb * shape;
        h.density = t * t / (4 * length(cross(light.right.xyz, light.up.xyz)) * abs(facing));
        return h;
    }
    float radius = light.direction.w, d2 = dot(to, to), r2 = radius * radius, along = dot(to, direction);
    if (radius <= 0) return h;
    float3 across = to - direction * along;
    float half2 = r2 - dot(across, across);
    bool inside = d2 <= r2;
    if (half2 < 0 || (!inside && along <= 0)) return h;
    float shape = light_shape(light, to);
    if (shape <= 0) return h;
    h.distance = inside ? along + sqrt(half2) : along - sqrt(half2);
    h.radiance = light.color.rgb * (shape / (kPi * r2));
    h.density = inside ? 1 / (4 * kPi) : 1 / (2 * kPi * cap(r2 / d2));
    return h;
}

// Roughly the light at `p`, in lux, for choosing between lights. Never 0 when some part of the light is above the
// horizon of `normal` and shines on `p`.
public float rt_light_importance(RtLight light, float3 p, float3 normal)
{
    float power = luminance(light.color.rgb);
    if (light.type == kRtDirectional) return -dot(light.direction.xyz, normal) + sin(light.direction.w) <= 0 ? 0 : power;
    float3 to = light.position.xyz - p;
    float shape = light_shape(light, to), d2 = dot(to, to);
    if (shape <= 0) return 0;
    if (light.type == kRtRect)
    {
        if (light.two_sided == 0 && dot(light.direction.xyz, to) >= 0) return 0;
        if (dot(to, normal) + abs(dot(light.right.xyz, normal)) + abs(dot(light.up.xyz, normal)) <= 0) return 0;
        float area = 4 * length(cross(light.right.xyz, light.up.xyz));
        return power * shape * area / max(d2, area * 0.25);
    }
    float radius = light.direction.w;
    if (dot(to, normal) + radius <= 0) return 0;
    return power * shape / max(d2, max(radius * radius, 1e-12));
}

// ---- Emissive triangles

public struct RtEmissiveSample
{
    public RtLightSample sample;
    public float3 position;  // on the triangle
    public float3 normal;    // geometric, on the side of the receiving point
    public float extent;     // of the triangle, as in RtSurface
}
// One point on all emissive triangles, chosen as RtEmissive says. `u.z` picks the triangle.
public RtEmissiveSample rt_sample_emissive(RtScene scene, float3 p, float4 u)
{
    RtEmissiveSample o;
    o.sample = { float3(0, 0, 1), 0, float3(0), 0 };
    o.position = o.normal = 0;
    o.extent = 0;
    if (scene.emissive_count == 0) return o;
    uint index = min(uint(u.z * scene.emissive_count), scene.emissive_count - 1);
    if (u.w >= scene.emissive[index].edge1.w) index = scene.emissive[index].alias;
    RtEmissive e = scene.emissive[index];
    float root = sqrt(u.x);
    float2 b = float2(root * (1 - u.y), root * u.y);
    o.position = e.origin.xyz + e.edge1.xyz * b.x + e.edge2.xyz * b.y;
    float3 third = e.edge2.xyz - e.edge1.xyz;
    o.extent = sqrt(max(dot(e.edge1.xyz, e.edge1.xyz), max(dot(e.edge2.xyz, e.edge2.xyz), dot(third, third))));
    float3 to = o.position - p, face = cross(e.edge1.xyz, e.edge2.xyz);
    float d2 = dot(to, to);
    o.sample.distance = sqrt(d2);
    o.sample.direction = to / max(o.sample.distance, 1e-20);
    o.normal = normalize(face);
    float cosine = -dot(o.normal, o.sample.direction);
    if (cosine < 0) o.normal = -o.normal;
    cosine = abs(cosine);
    RtGeometry g = scene.geometries[scene.instances[e.instance].first_geometry + e.geometry];
    RtMaterial m = scene.materials[g.material];
    if (cosine <= 1e-7 || e.origin.w <= 0) return o;
    float3 radiance = e.radiance.rgb;
    // The same filtered colour as a ray that reached the triangle by chance.
    if ((m.flags & (4 | 32)) != 0)
    {
        RtHit hit = { o.sample.distance, e.instance, e.geometry, e.primitive, b };
        radiance = rt_material(scene, rt_surface(scene, hit, o.sample.direction)).emissive;
    }
    o.sample.density = e.edge2.w * d2 / cosine;
    // A ray that meets the triangle by chance is stopped by a part of it only, see alpha_threshold. This light must be that part too.
    o.sample.light = radiance * rt_coverage(scene, scene.instances[e.instance].first_geometry + e.geometry, m, e.primitive, b) / o.sample.density;
    return o;
}
// The density with which rt_sample_emissive chooses the direction of a hit at distance t.
public float rt_emissive_density(RtScene scene, RtSurface s, float3 direction, float t)
{
    if (s.first_emissive == kRtNone || scene.emissive_count == 0) return 0;
    return scene.emissive[s.first_emissive].edge2.w * t * t / max(abs(dot(s.geometric_normal, direction)), 1e-7);
}

// ---- Sky

// By radiance for a panorama; by cosine around `normal`, the geometric one, for a uniform sky. A panorama without a table is a
// mistake of the caller (kRtNoSkyTable), and shows as one: light and density are NaN.
static const float kRtMistake = asfloat(0x7FC00000u);
public RtLightSample rt_sample_sky(RtScene scene, float3 normal, float4 u)
{
    RtLightSample s = { normal, kRtFar, float3(0), 0 };
    if (scene.sky_kind == kRtSkyUniform)
    {
        float3 t, b;
        basis(normal, t, b);
        float r = sqrt(u.x), phi = 2 * kPi * u.y, z = sqrt(max(0, 1 - u.x));
        if (z <= 0) return s;
        s.direction = normalize(t * (r * cos(phi)) + b * (r * sin(phi)) + normal * z);
        s.density = z / kPi;
    }
    else if (scene.sky_kind == kRtSkyPanorama && (scene.flags & kRtNoSkyTable) != 0)
    {
        s.light = kRtMistake;
        s.density = kRtMistake;
        return s;
    }
    else if (scene.sky_kind == kRtSkyPanorama && scene.sky_radiance.w > 0)
    {
        uint count = scene.sky_width * scene.sky_height, index = min(uint(u.z * count), count - 1);
        RtSkyTexel texel = scene.sky_table[index];
        if (u.w >= texel.keep)
        {
            index = texel.alias;
            texel = scene.sky_table[index];
        }
        float2 uv = (float2(index % scene.sky_width, index / scene.sky_width) + u.xy) / float2(scene.sky_width, scene.sky_height);
        float sine = sin(uv.y * kPi);
        if (sine <= 0 || texel.density <= 0) return s;
        s.direction = rt_sky_direction(uv);
        s.density = texel.density / (2 * kPi * kPi * sine);
    }
    else return s;
    s.light = rt_sky(scene, s.direction) / s.density;
    return s;
}
public float rt_sky_density(RtScene scene, float3 normal, float3 direction)
{
    if (scene.sky_kind == kRtSkyUniform) return max(dot(normal, direction), 0) / kPi;
    if (scene.sky_kind == kRtSkyPanorama && (scene.flags & kRtNoSkyTable) != 0) return kRtMistake;
    if (scene.sky_kind != kRtSkyPanorama || scene.sky_radiance.w <= 0) return 0;
    float2 uv = rt_sky_uv(direction);
    uint2 at = min(uint2(uv * float2(scene.sky_width, scene.sky_height)), uint2(scene.sky_width, scene.sky_height) - 1);
    return scene.sky_table[at.y * scene.sky_width + at.x].density / (2 * kPi * kPi * max(sin(uv.y * kPi), 1e-7));
}
