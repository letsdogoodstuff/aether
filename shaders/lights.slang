// Light arriving from each kind of source, in physical units, and its reflection at a surface.
module lights;
import common;
import brdf;
import blue_noise;
import lamp_picture;

// Where a visibility test goes: a point on the source, varied per pixel and frame for soft shadows. Pixels side by side get points far
// apart on it, so a few of them together see all of it, and the edge of a shadow does not boil.
public struct Path { public float3 direction; public float distance; }

public interface IVisibility
{
    // The visible share of the light, 0 to 1.
    float visible(Light light, uint number, Surface surface, Path path, uint2 pixel);
    // Whether finding that out costs so much that a light which hardly shows is better asked only now and then.
    bool costly();
}

// In stored values, 1 being the exposure's white: a light that adds less than this is asked with the probability
// value / kAlwaysAsked, and counts divided by it (Russian roulette). So it adds 0 or kAlwaysAsked, under half of the
// first step of an 8-bit sRGB display (1/3295): 16 such lights at once still deviate by less than a step.
static const float kAlwaysAsked = 1.0 / 12000;

// For the roulette: its own start per pixel and light, and golden-ratio steps over frames, which are independent of
// those of blue_2d. So the choice says nothing about the point on the light.
float roulette_number(uint2 pixel, uint number, uint frame)
{
    uint start = hash(pixel.x + hash(pixel.y + hash(number + 0x40000)));
    return float((start + frame * 2654435769u) >> 8) / 16777216.0;
}

// Full intensity over most of the range, then a smooth end. Inside, inverse-square falloff is exact.
public float range_window(float d, float range) { return 1 - smoothstep(0.75, 1.0, d / range); }

public bool painted(Light light) { return painted_lamp(light.type, light.two_sided, light.right.xyz); }
public float response(Light light, float d2, float d)
{
    if (painted(light)) return painted_window(d2, light.position.w, light.direction.w, light.right.y);
    return range_window(d, light.position.w);
}
public float spotlight(Light light, float3 to)
{
    float cosine = dot(-to, light.direction.xyz);
    if (painted(light)) return painted_cone(cosine, light.right.w, light.up.x);
    float t = saturate((cosine - light.right.w) * light.up.w);
    return t * t * (3 - 2 * t);
}

float3 on_disk(float3 axis, float radius, float2 u)
{
    float3 t, b;
    basis(axis, t, b);
    float r = radius * sqrt(u.x), phi = 2 * kPi * u.y;
    return t * (r * cos(phi)) + b * (r * sin(phi));
}

// The reflected light is that of the whole source. A target below the surface's horizon would be hidden by the surface
// itself, and that light be taken away though it was never counted; the opposite point is above it if the centre is.
float3 above_horizon(float3 center, float3 offset, float3 n) { return dot(center + offset, n) > 0 ? offset : -offset; }

// From the surface to a point on the rectangle, chosen as often as it adds to the irradiance. So the share of visible
// points is the share of visible light, also in a penumbra and where the horizon cuts the rectangle. Of 4 x 4 cells
// each is weighed at its centre, and u is stretched to fit, so evenly spread u give evenly spread points.
float3 toward_rect(Light light, float3 to, float3 n, float2 u)
{
    float4 weight[4], rows;
    for (uint y = 0; y < 4; ++y)
    {
        for (uint x = 0; x < 4; ++x)
        {
            float2 e = (float2(x, y) + 0.5) / 2 - 1;
            float3 at = to + light.right.xyz * e.x + light.up.xyz * e.y;
            float d2 = dot(at, at);
            weight[y][x] = max(dot(at, n), 0) * abs(dot(at, light.direction.xyz)) / max(d2 * d2, 1e-20);
        }
        rows[y] = dot(weight[y], float4(1));
    }
    float left = u.y * dot(rows, float4(1));
    if (dot(rows, float4(1)) <= 0) return to;
    uint2 cell = 0;
    while (cell.y < 3 && left >= rows[cell.y]) left -= rows[cell.y++];
    while (cell.y > 0 && rows[cell.y] <= 0) --cell.y;
    float4 row = weight[cell.y];
    float2 within;
    within.y = saturate(left / rows[cell.y]);
    left = u.x * rows[cell.y];
    while (cell.x < 3 && left >= row[cell.x]) left -= row[cell.x++];
    while (cell.x > 0 && row[cell.x] <= 0) --cell.x;
    within.x = saturate(left / row[cell.x]);
    float2 middle = (float2(cell) + 0.5) / 2 - 1, away = (within - 0.5) / 2;
    float3 center = to + light.right.xyz * middle.x + light.up.xyz * middle.y;
    return center + above_horizon(center, light.right.xyz * away.x + light.up.xyz * away.y, n);
}

// Irradiance over pi of a unit-radiance rectangle, exact, with the part below the horizon cut off (Lambert's formula).
public float rect_form_factor(float3 p, float3 n, float3 center, float3 x, float3 y)
{
    float3 corner[4] = { center - x - y - p, center + x - y - p, center + x + y - p, center - x + y - p };
    float3 polygon[5];
    uint count = 0;
    for (uint i = 0; i < 4; ++i)
    {
        float3 a = corner[i], b = corner[(i + 1) & 3];
        float ha = dot(a, n), hb = dot(b, n);
        if (ha > 0) polygon[count++] = normalize(a);
        if (ha > 0 != hb > 0) polygon[count++] = normalize(lerp(a, b, ha / (ha - hb)));
    }
    if (count < 3) return 0;
    float sum = 0;
    for (uint i = 0; i < count; ++i)
    {
        float3 a = polygon[i], b = polygon[i + 1 == count ? 0 : i + 1];
        float3 c = cross(a, b);
        float s = length(c);
        if (s > 1e-7) sum += atan2(s, dot(a, b)) / s * dot(c, n);
    }
    return abs(sum) / (2 * kPi);
}

struct RectHit { float distance; float cosine; }  // distance is negative without a hit
RectHit hit_rect(Light light, float3 p, float3 direction)
{
    RectHit h = { -1, 0 };
    float facing = -dot(light.direction.xyz, direction);
    if (light.two_sided != 0 ? facing == 0 : facing <= 0) return h;
    float t = dot(p - light.position.xyz, light.direction.xyz) / facing;
    if (t <= 0) return h;
    float3 q = p + direction * t - light.position.xyz;
    if (abs(dot(q, light.right.xyz)) > dot(light.right.xyz, light.right.xyz) || abs(dot(q, light.up.xyz)) > dot(light.up.xyz, light.up.xyz)) return h;
    h.distance = t;
    h.cosine = abs(facing);
    return h;
}

// Reflection of a rectangle by one sample of the light and one of the surface, combined by the balance heuristic.
float3 rect_specular(Light light, Surface s, float area, float2 on_light, float2 on_surface)
{
    float alpha2 = min(s.alpha * s.alpha + s.turns, 1);
    float3 sum = 0;
    float3 to = light.position.xyz + light.right.xyz * (on_light.x * 2 - 1) + light.up.xyz * (on_light.y * 2 - 1) - s.position;
    float d2 = dot(to, to);
    float3 l = to / sqrt(d2);
    float cosine = -dot(light.direction.xyz, l), n_dot_l = dot(s.normal, l);
    if (light.two_sided != 0) cosine = abs(cosine);
    if (cosine > 1e-4 && n_dot_l > 0)
    {
        float light_pdf = d2 / (area * cosine);
        float surface_pdf = visible_normal_pdf(s.n_dot_v, ggx_d(s.normal, normalize(s.view + l), alpha2), alpha2);
        sum += specular(s, l, 0, s.turns) * (n_dot_l / (light_pdf + surface_pdf));
    }
    float3 t, b;
    basis(s.normal, t, b);
    float3 v = normalize(float3(dot(s.view, t), dot(s.view, b), max(dot(s.view, s.normal), 1e-3)));
    float3 h = sample_visible_normal(v, sqrt(alpha2), on_surface), r = reflect(-v, h);
    if (r.z > 0)
    {
        l = t * r.x + b * r.y + s.normal * r.z;
        RectHit hit = hit_rect(light, s.position, l);
        if (hit.distance > 0)
        {
            float light_pdf = hit.distance * hit.distance / (area * hit.cosine);
            float surface_pdf = visible_normal_pdf(s.n_dot_v, ggx_d(s.normal, normalize(s.view + l), alpha2), alpha2);
            sum += specular(s, l, 0, s.turns) * (r.z / (light_pdf + surface_pdf));
        }
    }
    return sum;
}

public bool unshadowed(Light light, uint number, Surface s, uint2 pixel, uint frame, out float3 result)
{
    Path none;
    return unshadowed(light, number, s, pixel, frame, false, result, none);
}

// The plain direct programs only run after upload_lights checked the entire
// buffer. Keep rectangle sampling, including its four-by-four visibility
// distribution and specular MIS, out of their inner loop.
public bool rectangular_source(Light light)
{
#ifdef PLAIN_DIRECT_LIGHTS
    return false;
#else
    return light.type == kRect;
#endif
}

// The picture of a point or spot lamp that has one, towards `from` seen from it.
public float3 thrown(Light light, float3 from)
{
#ifdef PLAIN_DIRECT_LIGHTS
    return 1;
#else
    return lamp_picture(nonuniform(light.pattern), nonuniform(light.pattern_sampler), light.type == kSpot, from, light.right.xyz, light.up.xyz, light.direction.xyz, light.right.w, light.direction.w);
#endif
}

// What one light would send to a white matt surface if nothing were in its way: irradiance over pi. Costs much less than `unshadowed`.
// What drifting clouds leave of the sun at p.
public float shaded(Light light, float3 p)
{
#ifdef PLAIN_DIRECT_LIGHTS
    return 1;
#else
    return sun_shade(nonuniform(light.pattern), nonuniform(light.pattern_sampler), p, -light.direction.xyz, light.right, light.up.x);
#endif
}

// What one light would send to a white matt surface if nothing were in its way: irradiance over pi. Costs much less than `unshadowed`.
public float3 open_light(Light light, float3 position, float3 normal)
{
    if (light.type == kDirectional)
    {
        float3 sent = light.color.rgb * (max(-dot(normal, light.direction.xyz), 0) / kPi);
        if (light.two_sided != 0) sent *= shaded(light, position);
        return sent;
    }
    float3 to = light.position.xyz - position;
    float d2 = dot(to, to), range = light.position.w;
    if (d2 >= range * range) return 0;
    float d = sqrt(d2), window = response(light, d2, d);
    if (rectangular_source(light))
    {
        if (light.two_sided == 0 && dot(light.direction.xyz, to) >= 0) return 0;
        return light.color.rgb * (window * rect_form_factor(position, normal, light.position.xyz, light.right.xyz, light.up.xyz));
    }
    float3 l = to / max(d, 1e-6);
    float cone = 1, radius = light.direction.w;
    if (light.type == kSpot) cone = spotlight(light, l);
    float3 open = light.color.rgb * (cone * window * max(dot(normal, l), 0) / (max(d2, max(radius * radius, 1e-6)) * kPi));
    if (light.two_sided != 0) open *= thrown(light, -to);
    return open;
}

public struct Reflected { public float3 light; public float sun_visibility; }

// A host may turn a lamp's highlight all the way off, e.g. a diffuse wall
// wash. Do no GGX or subpixel-lobe work for it. Keep every nonzero lobe.
float3 analytic_response(Light light, Surface s, float3 l, float widen)
{
    float highlight = painted(light) ? light.right.z : 1;
    float3 outwards = s.diffuse / kPi;
    if (highlight != 0) outwards += highlight * specular(s, l, widen, s.turns);
    return outwards;
}

// What one light would add to the radiance leaving the surface, in nits, if nothing were in its way, and the way to it. False if it is out
// of reach or behind the surface.
public bool unshadowed(Light light, uint number, Surface s, uint2 pixel, uint frame, out float3 result, out Path path)
{
    return unshadowed(light, number, s, pixel, frame, true, result, path);
}
// Without `way` the path is left out, which costs about as much as the light.
bool unshadowed(Light light, uint number, Surface s, uint2 pixel, uint frame, bool way, out float3 result, out Path path)
{
    result = 0;
    path = {};
    if (light.type == kDirectional)
    {
        float3 l = -light.direction.xyz;
        float n_dot_l = dot(s.normal, l);
        if (n_dot_l <= 0) return false;
        float radius = light.direction.w;
        result = light.color.rgb * n_dot_l * analytic_response(light, s, l, radius * radius / 4);
        if (light.two_sided != 0) result *= shaded(light, s.position);
        if (!way) return true;
        // Sample the disk only for an actual soft shadow. A hard light still
        // traces its visibility ray, exactly towards the centre.
        if (radius == 0) path.direction = normalize(l);
        else path.direction = normalize(l + above_horizon(l, on_disk(l, tan(min(radius, 1.5)), blue_2d(pixel, number, frame)), s.normal));
        path.distance = 1e6;
    }
    else
    {
        float3 to = light.position.xyz - s.position;
        float d2 = dot(to, to), range = light.position.w;
        if (d2 >= range * range) return false;
        float d = sqrt(d2);
        if (rectangular_source(light))
        {
            // Seen from behind there is nothing.
            if (light.two_sided == 0 && dot(light.direction.xyz, to) >= 0) return false;
            float form = rect_form_factor(s.position, s.normal, light.position.xyz, light.right.xyz, light.up.xyz);
            if (form <= 0) return false;
            float2 u = blue_2d(pixel, number, frame);
            float window = response(light, d2, d);
            float area = 4 * length(cross(light.right.xyz, light.up.xyz));
            result = light.color.rgb * window * (s.diffuse * form + rect_specular(light, s, area, u, sample_2d(pixel, number + 0x10000, frame)));
            if (!way) return true;
            float3 at = toward_rect(light, to, s.normal, u);
            path.distance = length(at);
            path.direction = at / path.distance;
        }
        else
        {
            float radius = light.direction.w;
            float3 l = to / max(d, 1e-6);
            float n_dot_l = dot(s.normal, l);
            if (n_dot_l <= 0) return false;
            float cone = 1;
            if (light.type == kSpot)
            {
                cone = spotlight(light, l);
                if (cone <= 0) return false;
            }
            // Delay the host's power-law falloff until after the hemisphere and cone tests.
            float window = response(light, d2, d);
            float reach2 = max(d2, max(radius * radius, 1e-6));
            result = light.color.rgb * (cone * window * n_dot_l / reach2) * analytic_response(light, s, l, radius * radius / reach2 / 4);
            if (light.two_sided != 0) result *= thrown(light, -to);
            if (!way) return true;
            if (radius == 0)
            {
                path.direction = l;
                path.distance = d;
                return true;
            }
            float3 at = to + above_horizon(to, on_disk(l, radius, blue_2d(pixel, number, frame)), s.normal);
            path.distance = length(at);
            path.direction = at / max(path.distance, 1e-6);
        }
    }
    return true;
}

// Everything one light adds to the radiance leaving the surface, in nits. Where `visible` is costly, this is true only on
// average over frames for a light that hardly shows at this exposure; `always` asks for it in every frame.
public float3 reflect_light<V : IVisibility>(Light light, uint number, Surface s, V visibility, uint2 pixel, uint frame, float exposure,
                                             bool always, out float visible)
{
    visible = 1;
    float3 result;
    Path path;
    bool lit = unshadowed(light, number, s, pixel, frame, light.casts_shadows != 0, result, path);
    if (light.casts_shadows == 0)
    {
        if (!lit) result = 0;
        // A host can approximate a little diffuse return in direct-only mode.
        // Only its unshadowed point lights opt in. A negative cone exponent
        // carries the gain. Keep the authored color, decay and finite reach.
        if (light.type == kPoint && light.up.x < 0 && painted(light))
        {
            float3 offset = light.position.xyz - s.position;
            float d2 = dot(offset, offset), r2 = max(1e-6, light.position.w * light.position.w);
            if (d2 >= r2 || light.up.y == 0) return result;
            float q = d2 / r2, rim = saturate(1 - q * q);
            float soft2 = max(d2 + 0.25 * r2, max(1e-6, light.direction.w * light.direction.w));
            float fill = -light.up.x * light.up.y * rim * rim * pow(soft2, -0.5 * light.right.y);
            result += light.color.rgb * (s.diffuse * (fill / kPi));
        }
        return result;
    }
    if (!lit) return 0;
    float chance = 1;
    if (!always && visibility.costly())
    {
        chance = saturate(luminance(result) * exposure / kAlwaysAsked);
        if (chance < 1 && roulette_number(pixel, number, frame) >= chance) return 0;
    }
    visible = visibility.visible(light, number, s, path, pixel);
    if (painted(light)) visible = lerp(visible, 1.0, light.up.z);
    return result * (visible / chance);
}
