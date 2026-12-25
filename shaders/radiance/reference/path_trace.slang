// The reference path tracer: unidirectional paths with next-event estimation. The result converges to the exact solution for
// the surface model of shaders/brdf.slang; docs in aether/radiance/reference.h.
//
// A path is counted by its bounces: the surfaces between the light and the eye. 0 is light seen directly.
import aether.trace;
import common;
import brdf;
import rt_scene;
import rt_lights;

static const uint kMis = 0, kLightOnly = 1, kSurfaceOnly = 2;
static const uint kEngineModel = 0, kSeparateModel = 1;

struct Params
{
    RtScene scene;
    float4 eye;      // w: 1 for an orthographic camera
    float4 forward;
    float4 right;    // half the image's width at distance 1, or half its width if orthographic
    float4 up;
    uint2 size;
    uint first_row;
    uint sampling;
    uint first_sample, samples, first_bounce, last_bounce;
    uint seed, model, roulette_from;
    float clamp_indirect;  // luminance in nits of one path's indirect light; 0: off
    Texture2D<float2> brdf_table;
    SamplerState clamped;
    RWStructuredBuffer<float4> sums;  // kLayers per pixel, one layer after the other
}
ParameterBlock<Params> params;

static const uint kLayers = 9;
struct Layers
{
    float4 emission;           // w: rays traced
    float4 direct_diffuse;
    float4 indirect_diffuse;
    float4 direct_specular;
    float4 indirect_specular;  // w: squared luminance of the whole sample, for error estimates
    float4 albedo;             // w: 1 on a hit
    float4 normal;             // w: distance along the viewing direction
    float4 analytic_diffuse;   // the part of direct_diffuse that comes from RtLights
    float4 analytic_specular;
}

// Four independent numbers per call: pcg4d (Jarzynski and Olano, JCGT 2020).
struct Random
{
    uint4 key;
    [mutating] float4 next()
    {
        uint4 v = key * 1664525u + 1013904223u;
        ++key.w;
        v.x += v.y * v.w; v.y += v.z * v.x; v.z += v.x * v.y; v.w += v.y * v.z;
        v ^= v >> 16;
        v.x += v.y * v.w; v.y += v.z * v.x; v.z += v.x * v.y; v.w += v.y * v.z;
        return float4(v >> 8) / 16777216.0;
    }
}

float largest(float3 c) { return max(c.r, max(c.g, c.b)); }
// Power heuristic for a sample taken with density a that could also have been taken with density b.
float balance(float a, float b)
{
    float r = b / a;
    return 1 / (1 + r * r);
}

struct Bsdf
{
    Surface s;
    float scale;           // of the reflection
    float reflect_chance;  // of sampling the reflection rather than the base
    float3 geometric;
}
struct Response { float3 diffuse; float3 specular; float density; }  // times the cosine

Bsdf make_bsdf(RtSurface at, RtHitMaterial m, float3 view, bool water)
{
    Bsdf b;
    b.s = make_surface(at.position, at.normal, view, m.base_color, m.metallic, m.roughness, params.brdf_table, params.clamped, water ? kWaterMirrors : 0.04);
    b.scale = water ? 1 : lerp(m.specular, 1, m.metallic);
    b.geometric = at.geometric_normal;
    if (params.model == kSeparateModel)
    {
        // Lambert plus single scattering, simply added. Only for comparison with renderers that do that.
        b.s.f0 = lerp(float3(0.04 * m.specular), m.base_color, m.metallic);
        b.s.compensation = 1;
        b.s.diffuse = m.base_color * (1 - m.metallic);
        b.scale = m.specular > 0 || m.metallic > 0 ? 1 : 0;
    }
    else b.s.diffuse = m.base_color * (1 - m.metallic) * (1 - b.scale * b.s.reflectance);
    float r = luminance(b.s.reflectance) * b.scale, d = luminance(b.s.diffuse);
    b.reflect_chance = r <= 0 ? 0 : d <= 0 ? 1 : clamp(r / (r + d), 0.1, 0.9);
    return b;
}
Response evaluate(Bsdf b, float3 l)
{
    Response r = { float3(0), float3(0), 0 };
    float cosine = dot(b.s.normal, l);
    if (cosine <= 0 || dot(b.geometric, l) <= 0) return r;
    r.diffuse = b.s.diffuse * (cosine / kPi);
    r.density = (1 - b.reflect_chance) * cosine / kPi;
    if (b.reflect_chance > 0)
    {
        float alpha2 = b.s.alpha * b.s.alpha;
        r.specular = specular(b.s, l) * (b.scale * cosine);
        r.density += b.reflect_chance * visible_normal_pdf(b.s.n_dot_v, ggx_d(b.s.normal, normalize(b.s.view + l), alpha2), alpha2);
    }
    return r;
}
bool sample_direction(Bsdf b, float3 u, out float3 l)
{
    float3 t, c;
    basis(b.s.normal, t, c);
    float3 d;
    if (u.z < b.reflect_chance)
    {
        float3 v = normalize(float3(dot(b.s.view, t), dot(b.s.view, c), max(dot(b.s.view, b.s.normal), 1e-3)));
        d = reflect(-v, sample_visible_normal(v, b.s.alpha, u.xy));
    }
    else
    {
        float r = sqrt(u.x), phi = 2 * kPi * u.y;
        d = float3(r * cos(phi), r * sin(phi), sqrt(max(0, 1 - u.x)));
    }
    l = normalize(t * d.x + c * d.y + b.s.normal * d.z);
    return d.z > 0 && dot(l, b.geometric) > 0;
}

// How much a surface mirrors of what is only seen (RtMaterial::emissive_lights off), such as the flame around a lamp. In a smooth one it is a
// picture. A rough one spreads it like light, and that light is the lamp's, whose highlight is there already: both together would count it
// twice. The renderer has the same rule, since its rays find such a glow and its probes do not: kRaysOnly and kProbesOnly in refl.slang.
float mirrors_glow(float roughness) { return 1 - smoothstep(0.35, 0.5, roughness); }

struct Path
{
    float3 diffuse, specular;  // throughput, split by what the first surface did
    float3 seen;               // the part that every surface so far reflected, and none scattered: what the eye sees in mirrors, see mirrors_glow
    float3 sky_diffuse, sky_specular;  // factors on the sky's light, by what the last surface did: see rt_sky_diffuse
    uint bounce;               // surfaces so far
    float3 total;
    float3 first;              // the share of the first surface's light that water before it lets through

    // Light reaching the eye along this path, by a source that `bounces` surfaces lie before.
    [mutating] void add(inout Layers sum, uint bounces, float3 by_diffuse, float3 by_specular)
    {
        if (bounces > 1 && params.clamp_indirect > 0)
        {
            float l = luminance(by_diffuse + by_specular);
            if (l > params.clamp_indirect) { by_diffuse *= params.clamp_indirect / l; by_specular *= params.clamp_indirect / l; }
        }
        total += by_diffuse + by_specular;
        if (bounces == 1) { sum.direct_diffuse.rgb += by_diffuse; sum.direct_specular.rgb += by_specular; }
        else { sum.indirect_diffuse.rgb += by_diffuse; sum.indirect_specular.rgb += by_specular; }
    }
}

// Light that one sample of a source brings to the surface.
// `matte`: factor on what the surface scatters of it, less than 1 for the sky.
void add_sample(inout Path path, inout Layers sum, Bsdf b, RtLightSample s, float choice, Ray shadow, bool analytic, float matte = 1)
{
    Response r = evaluate(b, s.direction);
    r.diffuse *= matte;
    if (all(r.diffuse + r.specular <= 0)) return;
    float3 light = s.light / choice;
    if (s.density > 0 && params.sampling == kMis) light *= balance(s.density * choice, r.density);
    sum.emission.w += 1;
    if (rt_any(params.scene, shadow, analytic ? kRtMaskShadow : kRtMaskVisible)) return;
    if (!analytic) light *= rt_through_water(params.scene, shadow, s.density > 0 && shadow.t_max >= kRtFar);
    if (path.bounce == 0)
    {
        light *= path.first;
        path.add(sum, 1, light * r.diffuse, light * r.specular);
        if (analytic) { sum.analytic_diffuse.rgb += light * r.diffuse; sum.analytic_specular.rgb += light * r.specular; }
    }
    else path.add(sum, path.bounce + 1, light * path.diffuse * (r.diffuse + r.specular), light * path.specular * (r.diffuse + r.specular));
}

void trace_path(uint2 pixel, uint number, inout Layers sum)
{
    RtScene scene = params.scene;
    Random random = { uint4(pixel.x + pixel.y * params.size.x, number, params.seed, 0) };
    float2 point = (float2(pixel) + random.next().xy) / float2(params.size) * 2 - 1;
    float3 across = params.right.xyz * point.x - params.up.xyz * point.y;
    bool parallel = params.eye.w != 0;
    Ray ray = { params.eye.xyz + (parallel ? across : float3(0)), 0, normalize(params.forward.xyz + (parallel ? float3(0) : across)), kRtFar };
    float along = dot(ray.direction, params.forward.xyz);

    Path path = { float3(1), float3(0), float3(1), float3(1), float3(1), 0, float3(0), float3(1) };
    float density = 0;         // with which the ray's direction was sampled
    float3 leaving = 0;        // geometric normal where the ray starts
    float light_weights = 0;   // sum of the importances there
    const bool see_lights = params.sampling != kLightOnly;
    for (;; ++path.bounce)
    {
        // Water as the game has it: it tints what is seen through it, and lamps and the sun light what lies below as if it were dry.
        RtWetHit met = rt_closest_wet(scene, ray, false, path.bounce == 0 ? kRtMaskCamera : kRtMaskVisible);
        RtHit hit = met.hit;
        sum.emission.w += 1;
        const bool wanted = path.bounce >= params.first_bounce;  // the loop ends before last_bounce is exceeded
        float3 light = 0, only_seen = 0, sky = 0;
        RtSurface at = {};
        RtHitMaterial material = {};
        float reach = met.behind >= 0 ? met.behind : 1e30;
        if (hit.valid())
        {
            at = rt_surface(scene, hit, ray.direction);
            material = rt_material(scene, at);
            material.base_color *= met.own;
            material.emissive *= met.share;
        }
        if (wanted && (path.bounce == 0 || see_lights))
        {
            for (uint i = 0; i < scene.light_count; ++i)
            {
                RtLight source = scene.lights[i];
                if (path.bounce == 0 && source.camera_visible == 0) continue;
                RtLightHit h = rt_hit_light(source, ray.origin, ray.direction);
                if (h.distance < 0) continue;
                // Analytic lights shine through what casts no shadow, whether they are met or aimed at. The eye does not see them through it.
                if (h.distance > reach && (path.bounce == 0 || rt_any(scene, { ray.origin, 0, ray.direction, h.distance }, kRtMaskShadow))) continue;
                float weight = 1;
                if (path.bounce > 0 && params.sampling == kMis && light_weights > 0)
                    weight = balance(density, h.density * rt_light_importance(source, ray.origin, leaving) / light_weights);
                light += h.radiance * weight;
            }
            if (path.bounce == 1) { sum.analytic_diffuse.rgb += light * path.diffuse; sum.analytic_specular.rgb += light * path.specular; }
            if (!hit.valid())
            {
                float weight = path.bounce > 0 && params.sampling == kMis ? balance(density, rt_sky_density(scene, leaving, ray.direction)) : 1;
                sky = rt_sky(scene, ray.direction) * weight;
            }
        }

        if (hit.valid())
        {
            if (wanted && (path.bounce == 0 || see_lights) && any(material.emissive > 0))
            {
                float weight = path.bounce > 0 && params.sampling == kMis ? balance(density, rt_emissive_density(scene, at, ray.direction, hit.t)) : 1;
                if (material.only_seen) only_seen = material.emissive;  // nothing samples it as a light, so there is nothing to weigh
                else light += material.emissive * weight;
            }
            if (path.bounce == 0)
            {
                sum.albedo += float4(material.base_color, 1);
                sum.normal += float4(at.normal, hit.t * along);
            }
        }
        if (any(light + only_seen + sky > 0))
        {
            if (path.bounce == 0) { light += only_seen + sky; sum.emission.rgb += light; path.total += light; }
            else path.add(sum, path.bounce, (light + sky * path.sky_diffuse) * path.diffuse, (light + sky * path.sky_specular) * path.specular + only_seen * path.seen);
        }
        if (!hit.valid() || path.bounce >= params.last_bounce) break;
        if (path.bounce == 0) path.first = met.share;
        path.diffuse *= met.share;
        path.specular *= met.share;
        path.seen *= met.share;

        Bsdf b = make_bsdf(at, material, -ray.direction, met.water);
        float3 start = rt_offset(at);
        leaving = at.geometric_normal;
        light_weights = 0;
        if (path.bounce + 1 >= params.first_bounce)
        {
            // One light, chosen by importance in a single pass over all of them.
            float4 u = random.next();
            uint chosen = kRtNone;
            float chosen_weight = 0;
            for (uint i = 0; i < scene.light_count; ++i)
            {
                float w = rt_light_importance(scene.lights[i], start, leaving);
                if (w <= 0) continue;
                light_weights += w;
                float p = w / light_weights;
                if (u.z < p) { chosen = i; chosen_weight = w; u.z /= p; }
                else u.z = (u.z - p) / (1 - p);
            }
            if (chosen != kRtNone)
            {
                RtLightSample s = rt_sample_light(scene.lights[chosen], start, u.xy);
                if (s.valid() && (s.density == 0 || params.sampling != kSurfaceOnly))
                    add_sample(path, sum, b, s, chosen_weight / light_weights, { start, 0, s.direction, s.distance }, true);
            }
            if (scene.emissive_count > 0 && params.sampling != kSurfaceOnly)
            {
                RtEmissiveSample e = rt_sample_emissive(scene, start, random.next());
                if (e.sample.valid())
                {
                    // Stop just before the triangle itself.
                    float3 to = rt_offset(e.position, e.normal, e.extent) - start;
                    float d = length(to);
                    add_sample(path, sum, b, e.sample, 1, { start, 0, to / max(d, 1e-20), d }, false);
                }
            }
            if (scene.sky_kind != kRtSkyNone && params.sampling != kSurfaceOnly)
            {
                RtLightSample s = rt_sample_sky(scene, leaving, random.next());
                if (s.valid()) add_sample(path, sum, b, s, 1, { start, 0, s.direction, s.distance }, false, scene.sky_diffuse);
            }
        }

        float4 u = random.next();
        float3 l;
        if (!sample_direction(b, u.xyz, l)) break;
        Response r = evaluate(b, l);
        density = r.density;
        if (density <= 0) break;
        path.sky_diffuse = scene.sky_diffuse;
        path.sky_specular = 1;
        if (path.bounce == 0) { path.diffuse = path.first * r.diffuse / density; path.specular = path.first * r.specular / density; }
        path.seen *= r.specular / density * mirrors_glow(b.s.roughness);
        if (path.bounce > 0)
        {
            float3 through = (r.diffuse + r.specular) / density;
            path.sky_diffuse = path.sky_specular = (r.diffuse * scene.sky_diffuse + r.specular) / max(r.diffuse + r.specular, 1e-20);
            path.diffuse *= through;
            path.specular *= through;
        }
        float strongest = largest(path.diffuse + path.specular);
        if (strongest <= 0) break;
        if (path.bounce + 1 >= params.roulette_from)
        {
            float survival = min(strongest, 0.95);
            if (u.w >= survival) break;
            path.diffuse /= survival;
            path.specular /= survival;
            path.seen /= survival;
        }
        Ray next = { start, 0, l, kRtFar };
        ray = next;
    }
    float y = luminance(path.total);
    sum.indirect_specular.w += y * y;
}

[shader("compute")][numthreads(8, 8, 1)]
void path_trace(uint3 id : SV_DispatchThreadID)
{
    uint2 pixel = id.xy + uint2(0, params.first_row);
    if (any(pixel >= params.size)) return;
    Layers sum = { float4(0), float4(0), float4(0), float4(0), float4(0), float4(0), float4(0), float4(0), float4(0) };
    for (uint i = 0; i < params.samples; ++i) trace_path(pixel, params.first_sample + i, sum);
    uint at = pixel.y * params.size.x + pixel.x, layer = params.size.x * params.size.y;
    params.sums[at] += sum.emission;
    params.sums[at + layer] += sum.direct_diffuse;
    params.sums[at + layer * 2] += sum.indirect_diffuse;
    params.sums[at + layer * 3] += sum.direct_specular;
    params.sums[at + layer * 4] += sum.indirect_specular;
    params.sums[at + layer * 5] += sum.albedo;
    params.sums[at + layer * 6] += sum.normal;
    params.sums[at + layer * 7] += sum.analytic_diffuse;
    params.sums[at + layer * 8] += sum.analytic_specular;
}
