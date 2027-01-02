// Whole images: rasterization against rays, and the upscaler.
#include <cmath>
#include <numbers>

#include "aether/core/math.h"
#include "gpu.h"
#if defined(__APPLE__)
#include "metalfx.h"
#endif

using namespace test;
using aether::Mat4;
using aether::Vec3;
namespace {

struct Instance {
    Mat4 model;
    std::array<float, 4> color;
    std::uint32_t first_index, base_vertex;
    std::uint64_t pad = 0;
};
struct Params {
    Mat4 view_projection;
    std::array<float, 4> eye, right, up, forward, light;
    std::array<float, 2> jitter{};
    std::array<std::uint32_t, 2> size;
    rhi::Descriptor scene, instances, positions, indices, color, id;
};

Vec3 minus(Vec3 a, Vec3 b) { return {a.x - b.x, a.y - b.y, a.z - b.z}; }
Vec3 cross(Vec3 a, Vec3 b) { return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x}; }
float dot(Vec3 a, Vec3 b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
Vec3 unit(Vec3 a) { const float s = 1 / std::sqrt(dot(a, a)); return {a.x * s, a.y * s, a.z * s}; }
std::array<float, 4> times(Vec3 a, float s) { return {a.x * s, a.y * s, a.z * s, 0}; }

// Ground, boxes and spheres.
struct Scene {
    struct Mesh { std::uint32_t first_index, index_count, base_vertex, vertex_count; };
    std::vector<float> positions;
    std::vector<std::uint32_t> indices;
    std::vector<Mesh> meshes;
    std::vector<Instance> instances;
    std::vector<std::size_t> mesh_of;
    Buffer position_buffer, index_buffer, instance_buffer;
    std::vector<Accel> blases;
    Accel tlas;

    void begin_mesh() { meshes.push_back({static_cast<std::uint32_t>(indices.size()), 0, static_cast<std::uint32_t>(positions.size() / 3), 0}); }
    void end_mesh() {
        meshes.back().index_count = static_cast<std::uint32_t>(indices.size()) - meshes.back().first_index;
        meshes.back().vertex_count = static_cast<std::uint32_t>(positions.size() / 3) - meshes.back().base_vertex;
    }
    void add(std::size_t mesh, Vec3 at, aether::Quat rotation, Vec3 scale, std::array<float, 4> color) {
        instances.push_back({.model = aether::compose(at, rotation, scale), .color = color, .first_index = meshes[mesh].first_index, .base_vertex = meshes[mesh].base_vertex});
        mesh_of.push_back(mesh);
    }

    Scene() {
        begin_mesh();
        positions.insert(positions.end(), {-1, 0, -1, 1, 0, -1, -1, 0, 1, 1, 0, 1});
        indices.insert(indices.end(), {0, 2, 1, 1, 2, 3});
        end_mesh();
        begin_mesh();
        for (std::uint32_t i = 0; i < 8; ++i)
            for (std::uint32_t axis = 0; axis < 3; ++axis) positions.push_back((i >> axis & 1) != 0 ? 1 : -1);
        indices.insert(indices.end(), {0, 2, 1, 1, 2, 3, 4, 5, 6, 5, 7, 6, 0, 1, 4, 1, 5, 4, 2, 6, 3, 3, 6, 7, 0, 4, 2, 2, 4, 6, 1, 3, 5, 3, 7, 5});
        end_mesh();
        begin_mesh();
        constexpr std::uint32_t rings = 24, segments = 48;
        for (std::uint32_t r = 0; r <= rings; ++r)
            for (std::uint32_t s = 0; s <= segments; ++s) {
                const float theta = std::numbers::pi_v<float> * static_cast<float>(r) / rings, phi = 2 * std::numbers::pi_v<float> * static_cast<float>(s) / segments;
                positions.insert(positions.end(), {std::sin(theta) * std::cos(phi), std::cos(theta), std::sin(theta) * std::sin(phi)});
            }
        for (std::uint32_t r = 0; r < rings; ++r)
            for (std::uint32_t s = 0; s < segments; ++s) {
                const std::uint32_t a = r * (segments + 1) + s, b = a + segments + 1;
                indices.insert(indices.end(), {a, a + 1, b, b, a + 1, b + 1});
            }
        end_mesh();

        add(0, {0, 0, 0}, {}, {12, 1, 12}, {0.8f, 0.8f, 0.8f, 1});
        for (int i = 0; i < 24; ++i) {
            const float f = static_cast<float>(i), angle = f * 2.4f, radius = 1.2f + f * 0.28f, size = 0.35f + 0.25f * std::fabs(std::sin(f * 1.7f));
            const std::array<float, 4> color{0.5f + 0.5f * std::sin(f), 0.5f + 0.5f * std::sin(f + 2), 0.5f + 0.5f * std::sin(f + 4), 1};
            const Vec3 at{std::cos(angle) * radius, size * 1.2f, std::sin(angle) * radius};
            if (i % 2 == 0) add(1, at, aether::quat_from_euler(f * 0.3f, f, 0.2f), {size, size * 0.7f, size * 0.5f}, color);
            else add(2, at, {}, {size, size, size}, color);
        }
        position_buffer = upload(positions, "positions");
        index_buffer = upload(indices, "indices");
        instance_buffer = upload(instances, "instances");
        for (const Mesh& m : meshes)
            blases.push_back(ok(device().create_blas({.triangles = {{.vertices = position_buffer, .vertex_offset = std::uint64_t{m.base_vertex} * 12, .vertex_count = m.vertex_count,
                .indices = index_buffer, .index_offset = std::uint64_t{m.first_index} * 4, .triangle_count = m.index_count / 3}}})));
        tlas = ok(device().create_tlas({.max_instances = static_cast<std::uint32_t>(instances.size())}));
        std::vector<rhi::TlasInstance> list;
        for (std::uint32_t i = 0; i < instances.size(); ++i) {
            rhi::TlasInstance t{.blas = blases[mesh_of[i]], .id = i};
            for (std::size_t row = 0; row < 3; ++row)
                for (std::size_t column = 0; column < 4; ++column) t.transform[row * 4 + column] = instances[i].model.m[column * 4 + row];
            list.push_back(t);
        }
        run([&](rhi::CommandList& c) {
            for (const Accel& b : blases) c.build_blas(b);
            c.barrier(Use::accel_write, Use::accel_read);
            c.build_tlas(tlas, list);
            c.barrier(Use::accel_write, Use::accel_read);
        });
    }

    Params params(std::uint32_t width, std::uint32_t height) const {
        const Vec3 eye{7, 5, 9};
        const Vec3 forward = unit(minus({0, 0.3f, 0}, eye)), right = unit(cross(forward, {0, 1, 0})), up = cross(right, forward);
        const float tan_y = std::tan(0.4f), tan_x = tan_y * static_cast<float>(width) / static_cast<float>(height), near = 0.1f;
        // View, then a reversed-depth projection with the far plane at infinity: depth = near / distance.
        const Mat4 view{{right.x, up.x, -forward.x, 0, right.y, up.y, -forward.y, 0, right.z, up.z, -forward.z, 0, -dot(right, eye), -dot(up, eye), dot(forward, eye), 1}};
        const Mat4 projection{{1 / tan_x, 0, 0, 0, 0, 1 / tan_y, 0, 0, 0, 0, 0, -1, 0, 0, near, 0}};
        return {.view_projection = projection * view, .eye = times(eye, 1), .right = times(right, tan_x), .up = times(up, tan_y), .forward = times(forward, 1),
                .light = times(unit({0.5f, 1, 0.3f}), 1), .size = {width, height}, .scene = ok(device().tlas_descriptor(tlas)),
                .instances = ok(device().buffer_descriptor(instance_buffer)), .positions = ok(device().buffer_descriptor(position_buffer)),
                .indices = ok(device().buffer_descriptor(index_buffer)), .color = {}, .id = {}};
    }
};

void save(std::string_view name, const std::vector<std::uint8_t>& pixels, std::uint32_t width, std::uint32_t height) { write_png(name, width, height, pixels); }

std::vector<std::uint8_t> to_8bit(const std::vector<_Float16>& pixels) {
    std::vector<std::uint8_t> out;
    for (const _Float16 v : pixels) out.push_back(static_cast<std::uint8_t>(std::lround(std::clamp(static_cast<float>(v), 0.0f, 1.0f) * 255)));
    return out;
}

}  // namespace

TEST_CASE("a rasterized and a ray-traced image of the same scene agree") {
    constexpr std::uint32_t width = 960, height = 540;
    const Scene scene;
    const rhi::ShaderProgram program = compile("images.slang");
    ok(rhi::check_block(*program.binding("params"), sizeof(Params),
        {AETHER_HOST_FIELD(Params, view_projection), AETHER_HOST_FIELD(Params, eye), AETHER_HOST_FIELD(Params, right), AETHER_HOST_FIELD(Params, up), AETHER_HOST_FIELD(Params, forward),
         AETHER_HOST_FIELD(Params, light), AETHER_HOST_FIELD(Params, jitter), AETHER_HOST_FIELD(Params, size), AETHER_HOST_FIELD(Params, scene), AETHER_HOST_FIELD(Params, instances),
         AETHER_HOST_FIELD(Params, positions), AETHER_HOST_FIELD(Params, indices), AETHER_HOST_FIELD(Params, color), AETHER_HOST_FIELD(Params, id)}));
    const auto usage = rhi::TextureUsage::attachment | rhi::TextureUsage::storage;
    const rhi::TextureDesc color{.format = rhi::Format::rgba8_unorm, .width = width, .height = height, .usage = usage, .label = "color"};
    const rhi::TextureDesc id{.format = rhi::Format::r32_uint, .width = width, .height = height, .usage = usage, .label = "id"};
    const rhi::TextureDesc depth{.format = rhi::Format::d32_float, .width = width, .height = height, .usage = rhi::TextureUsage::attachment, .label = "depth"};
    const Texture raster_color = texture(color), raster_id = texture(id), ray_color = texture(color), ray_id = texture(id), z = texture(depth);
    const Pipeline raster = ok(device().create_graphics_pipeline(program, {.vertex = "raster_vertex", .fragment = "raster_fragment",
        .colors = {{color.format}, {id.format}}, .depth = depth.format, .cull = rhi::CullMode::back, .label = "raster"}));
    const Pipeline rays = compute_pipeline(program, "rays");
    Params params = scene.params(width, height);
    params.color = ok(device().storage_descriptor(ray_color));
    params.id = ok(device().storage_descriptor(ray_id));
    run([&](rhi::CommandList& c) {
        for (const rhi::TextureHandle t : {raster_color.get(), raster_id.get()}) c.barrier(t, Use::none, Use::color_target);
        c.barrier(z, Use::none, Use::depth_target);
        c.begin_rendering({.colors = {{.texture = raster_color, .clear = {0.35f, 0.5f, 0.75f, 1}}, {.texture = raster_id}}, .depth = {.texture = z}});
        c.bind_pipeline(raster);
        c.bind_block(0, params);
        for (std::uint32_t i = 0; i < scene.instances.size(); ++i) c.draw({.vertex_count = scene.meshes[scene.mesh_of[i]].index_count, .first_instance = i});
        c.end_rendering();
        for (const rhi::TextureHandle t : {ray_color.get(), ray_id.get()}) c.barrier(t, Use::none, Use::compute_write);
        c.bind_pipeline(rays);
        c.bind_block(0, params);
        c.dispatch((width + 7) / 8, (height + 7) / 8);
    });
    const auto a = read_texture_as<std::uint8_t>(raster_color, color, Use::color_target), b = read_texture_as<std::uint8_t>(ray_color, color, Use::compute_write);
    const auto ia = read_texture_as<std::uint32_t>(raster_id, id, Use::color_target), ib = read_texture_as<std::uint32_t>(ray_id, id, Use::compute_write);
    std::size_t other_triangle = 0, other_color = 0, covered = 0;
    std::vector<std::uint8_t> difference(a.size());
    for (std::size_t i = 0; i < ia.size(); ++i) {
        int largest = 0;
        for (std::size_t n = 0; n < 3; ++n) largest = std::max(largest, std::abs(a[i * 4 + n] - b[i * 4 + n]));
        covered += ib[i] != 0;
        other_triangle += ia[i] != ib[i];
        other_color += largest > 2;
        difference[i * 4] = static_cast<std::uint8_t>(std::min(255, largest * 8));
        difference[i * 4 + 1] = ia[i] != ib[i] ? 255 : 0;
        difference[i * 4 + 3] = 255;
    }
    save("scene_raster", a, width, height);
    save("scene_rays", b, width, height);
    save("scene_difference", difference, width, height);
    MESSAGE("of ", ia.size(), " pixels, ", covered, " show geometry; ", other_triangle, " show another triangle, ", other_color, " differ by more than 2/255");
    CHECK(covered > ia.size() / 3);
    CHECK(other_triangle < ia.size() / 1000);
    CHECK(other_color < ia.size() / 1000);
}

TEST_CASE("the temporal upscaler converges to the native image") {
    if (!device().has(rhi::Capability::temporal_upscaler)) return;
    constexpr std::uint32_t width = 960, height = 540, out_width = 1920, out_height = 1080;
    const Scene scene;
    const rhi::ShaderProgram program = compile("images.slang");
    const Pipeline rays = compute_pipeline(program, "rays"), still = compute_pipeline("upscale.slang", "still");
    const auto usage = rhi::TextureUsage::sampled | rhi::TextureUsage::storage | rhi::TextureUsage::attachment;
    const auto make = [&](rhi::Format format, std::uint32_t w, std::uint32_t h, const char* label) { return rhi::TextureDesc{.format = format, .width = w, .height = h, .usage = usage, .label = label}; };
    const rhi::TextureDesc big = make(rhi::Format::rgba16_float, out_width, out_height, "output");
    const Texture color = texture(make(rhi::Format::rgba16_float, width, height, "color")), id = texture(make(rhi::Format::r32_uint, width, height, "id"));
    const Texture depth = texture(make(rhi::Format::r32_float, width, height, "depth")), motion = texture(make(rhi::Format::rg16_float, width, height, "motion"));
    const Texture output = texture(big), native = texture(big), native_id = texture(make(rhi::Format::r32_uint, out_width, out_height, "native id"));
    const auto upscaler = ok(device().create_upscaler({.depth = rhi::Format::r32_float, .input_width = width, .input_height = height, .output_width = out_width, .output_height = out_height, .label = "upscaler"}));
    struct { rhi::Descriptor motion, depth; } still_block{ok(device().storage_descriptor(motion)), ok(device().storage_descriptor(depth))};

    run([&](rhi::CommandList& c) {
        for (const rhi::TextureHandle t : {id.get(), native.get(), native_id.get(), depth.get(), motion.get(), color.get(), output.get()}) c.barrier(t, Use::none, Use::compute_write);
        c.bind_pipeline(still);
        c.bind_block(0, still_block);
        c.dispatch(width / 8, (height + 7) / 8);
        Params p = scene.params(out_width, out_height);
        p.color = ok(device().storage_descriptor(native));
        p.id = ok(device().storage_descriptor(native_id));
        c.bind_pipeline(rays);
        c.bind_block(0, p);
        c.dispatch(out_width / 8, (out_height + 7) / 8);
        c.barrier(depth, Use::compute_write, Use::compute_read);
        c.barrier(motion, Use::compute_write, Use::compute_read);
    });
    const auto halton = [](int index, int base) {
        float f = 1, r = 0;
        for (; index > 0; index /= base) { f /= static_cast<float>(base); r += f * static_cast<float>(index % base); }
        return r;
    };
    rhi::Submission last{};
    for (int frame = 0; frame < 48; ++frame) {
        if (last.value > 2) ok(device().wait({last.queue, last.value - 2}));  // three frames in flight
        last = submit([&](rhi::CommandList& c) {
            Params p = scene.params(width, height);
            p.jitter = {halton(frame % 32 + 1, 2) - 0.5f, halton(frame % 32 + 1, 3) - 0.5f};
            p.color = ok(device().storage_descriptor(color));
            p.id = ok(device().storage_descriptor(id));
            {
                const auto pass = c.pass("trace");
                if (frame > 0) c.barrier(color, Use::compute_read, Use::compute_write);
                c.bind_pipeline(rays);
                c.bind_block(0, p);
                c.dispatch(width / 8, (height + 7) / 8);
                c.barrier(color, Use::compute_write, Use::compute_read);
            }
            const auto pass = c.pass("upscale");
            c.upscale(upscaler, {.color = color, .depth = depth, .motion = motion, .output = output, .jitter = p.jitter, .reset = frame == 0});
        });
    }
    ok(device().wait(last));
    const auto times = ok(device().timings(last));
    REQUIRE(times.size() == 2);
    MESSAGE("trace ", times[0].duration_ms, " ms, upscale ", times[1].duration_ms, " ms");
    // The scaler encodes its own passes; the timer around them must neither miss them nor include earlier frames.
    CHECK(times[1].start_ms >= times[0].duration_ms);
    CHECK(times[1].duration_ms > 0.3);
    // One picture alone can take longer when other programs use the GPU; of eight, the shortest says what the timer holds.
    double shortest = times[1].duration_ms;
    for (std::uint64_t before = 1; before < 8; ++before) shortest = std::min(shortest, ok(device().timings({last.queue, last.value - before})).at(1).duration_ms);
    MESSAGE("the shortest upscale of the last eight: ", shortest, " ms");
    CHECK(shortest > 0.3);
    CHECK(shortest < 25);
    const auto truth = to_8bit(read_texture_as<_Float16>(native, big, Use::compute_write)), result = to_8bit(read_texture_as<_Float16>(output, big, Use::compute_write));
    double sum = 0;
    for (std::size_t i = 0; i < truth.size(); ++i) sum += (truth[i] - result[i]) * (truth[i] - result[i]);
    const double psnr = 10 * std::log10(255.0 * 255.0 / (sum / static_cast<double>(truth.size() / 4 * 3)));
    save("upscaled_960x540_to_1920x1080", result, out_width, out_height);
    MESSAGE("upscaled against native: ", psnr, " dB");
    CHECK(psnr > 30);

    // Too many at once is an error, since MetalFX would silently read memory it already reused.
    std::vector<rhi::CommandList> lists;
    const rhi::UpscaleInputs inputs{.color = color, .depth = depth, .motion = motion, .output = output};
    for (int i = 0; i < rhi::kMaxUpscalesInFlight; ++i) {
        lists.push_back(ok(device().begin_commands()));
        lists.back().upscale(upscaler, inputs);
        CHECK(lists.back().errors().empty());
    }
    CHECK(rejected([&](rhi::CommandList& c) { c.upscale(upscaler, inputs); }).front().code == aether::ErrorCode::limit_exceeded);
    lists.clear();
    run([&](rhi::CommandList& c) { c.upscale(upscaler, inputs); });
}

#if defined(__APPLE__)
// MetalFX frees none of them (docs/architecture/rhi.md), so a host that switches its picture on and off would fill the memory.
TEST_CASE("upscalers that come and go take the memory of one") {
    if (!device().has(rhi::Capability::temporal_upscaler)) return;
    constexpr std::uint32_t width = 852, height = 480, out_width = 1280, out_height = 720;
    const auto use_one = [&](rhi::Device& d) {
        const auto texture = [&](rhi::Format format, std::uint32_t w, std::uint32_t h) {
            return ok(d.create_texture({.format = format, .width = w, .height = h, .usage = rhi::TextureUsage::sampled | rhi::TextureUsage::storage | rhi::TextureUsage::attachment, .label = "upscaled"}));
        };
        const auto color = texture(rhi::Format::rgba16_float, width, height), depth = texture(rhi::Format::r32_float, width, height);
        const auto motion = texture(rhi::Format::rg16_float, width, height), output = texture(rhi::Format::rgba16_float, out_width, out_height);
        const auto upscaler = ok(d.create_upscaler({.depth = rhi::Format::r32_float, .input_width = width, .input_height = height, .output_width = out_width, .output_height = out_height, .label = "comes and goes"}));
        auto list = ok(d.begin_commands(rhi::QueueType::graphics, "comes and goes"));
        for (const auto* t : {&color, &depth, &motion}) list.barrier(*t, rhi::Use::none, rhi::Use::compute_read);
        list.barrier(output, rhi::Use::none, rhi::Use::compute_write);
        list.upscale(upscaler, {.color = color, .depth = depth, .motion = motion, .output = output, .reset = true});
        ok(d.submit(std::move(list)));
        ok(d.wait_idle());
    };
    const auto taken = [&](const auto& turn) {
        turn();
        ok(device().wait_idle());
        const std::uint64_t before = device().memory().driver_allocated;
        for (int i = 0; i < 4; ++i) turn();
        ok(device().wait_idle());
        const std::uint64_t after = device().memory().driver_allocated;
        return after > before ? (after - before) >> 20 : 0;
    };
    CHECK(taken([&] { use_one(device()); }) < 40);  // 77 MB each, 308 in all, on macOS 27.3.1
    // Commands that are dropped leave MetalFX waiting for them. Without the validation layer the GPU hung for 4 s after that.
    {
        const auto upscaler = ok(device().create_upscaler({.depth = rhi::Format::r32_float, .input_width = width, .input_height = height, .output_width = out_width, .output_height = out_height}));
        const auto texture = [&](rhi::Format format, std::uint32_t w, std::uint32_t h) {
            return ok(device().create_texture({.format = format, .width = w, .height = h, .usage = rhi::TextureUsage::sampled | rhi::TextureUsage::storage | rhi::TextureUsage::attachment, .label = "dropped"}));
        };
        const auto color = texture(rhi::Format::rgba16_float, width, height), depth = texture(rhi::Format::r32_float, width, height);
        const auto motion = texture(rhi::Format::rg16_float, width, height), output = texture(rhi::Format::rgba16_float, out_width, out_height);
        auto list = ok(device().begin_commands(rhi::QueueType::graphics, "dropped"));
        list.upscale(upscaler, {.color = color, .depth = depth, .motion = motion, .output = output, .reset = true});
        CHECK(list.errors().empty());
    }
    use_one(device());
    // A host that stops ends its device too.
    CHECK(taken([&] { auto own = ok(rhi::Device::create({})); use_one(own); }) < 40);
}

TEST_CASE("a failure inside MetalFX is an error and breaks nothing else") {
    if (!device().has(rhi::Capability::temporal_upscaler)) return;
    const auto make = [](rhi::Format format, std::uint32_t size, const char* label) {
        return texture({.format = format, .width = size, .height = size, .usage = rhi::TextureUsage::sampled | rhi::TextureUsage::storage | rhi::TextureUsage::attachment, .label = label});
    };
    const Texture color = make(rhi::Format::rgba16_float, 64, "color"), depth = make(rhi::Format::r32_float, 64, "depth"), motion = make(rhi::Format::rg16_float, 64, "motion");
    const Texture output = make(rhi::Format::rgba16_float, 128, "output");
    const auto create = [] { return ok(device().create_upscaler({.depth = rhi::Format::r32_float, .input_width = 64, .input_height = 64, .output_width = 128, .output_height = 128, .label = "upscaler"})); };
    const auto upscaler = create();
    const rhi::UpscaleInputs inputs{.color = color, .depth = depth, .motion = motion, .output = output, .reset = true};
    run([&](rhi::CommandList& c) {
        for (const rhi::TextureHandle t : {color.get(), depth.get(), motion.get()}) c.barrier(t, Use::none, Use::compute_read);
        c.barrier(output, Use::none, Use::compute_write);
    });
    const auto record = [&](rhi::CommandList& c) {
        const auto pass = c.pass("upscale");
        c.upscale(upscaler, inputs);
        c.barrier(output, Use::compute_write, Use::compute_write);  // what follows in the list is still allowed
    };
    {
        const BrokenMetalFX broken;
        const auto errors = rejected(record);
        CHECK(errors.front().code == aether::ErrorCode::internal);
        CHECK(errors.front().message.find("broken for a test") != std::string::npos);
        // Dropped without finishing it.
        auto list = ok(device().begin_commands());
        const auto other = create();
        list.upscale(other, inputs);
        CHECK(list.errors().size() == 1);
    }
    // That upscaler stays unusable and says why; the device and a new upscaler work.
    const auto errors = rejected(record);
    CHECK(errors.front().code == aether::ErrorCode::conflict);
    CHECK(errors.front().message.find("broken for a test") != std::string::npos);
    const auto fresh = create();
    run([&](rhi::CommandList& c) {
        const auto pass = c.pass("upscale");
        c.upscale(fresh, inputs);
    });
}
#endif
