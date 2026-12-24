#include "gpu.h"

#include <algorithm>
#include <zlib.h>

#include <cmath>
#include <cstdlib>
#include <cstring>

#include "aether/platform/files.h"
#include "validation_layer.h"

namespace test {
namespace {
struct Context {
    Context() { complete_validation_layer(); }  // after the device, which loads that layer
    Logger logger;
    rhi::Device device = ok(rhi::Device::create({.logger = &logger, .label = "render tests"}));
    std::unique_ptr<render::Renderer> renderer = ok(render::Renderer::create(device, {.shaders = AETHER_SHADER_DIR}));
};
Context* made = nullptr;
Context& context() {
    static Context c;
    made = &c;
    return c;
}
// A static object goes too late for a renderer that has used MetalFX (docs/architecture/rhi.md).
struct End : doctest::IReporter {
    explicit End(const doctest::ContextOptions&) {}
    void test_run_end(const doctest::TestRunStats&) override {
        if (made != nullptr) made->renderer.reset();
    }
    void report_query(const doctest::QueryData&) override {}
    void test_run_start() override {}
    void test_case_start(const doctest::TestCaseData&) override {}
    void test_case_reenter(const doctest::TestCaseData&) override {}
    void test_case_end(const doctest::CurrentTestCaseStats&) override {}
    void test_case_exception(const doctest::TestCaseException&) override {}
    void subcase_start(const doctest::SubcaseSignature&) override {}
    void subcase_end() override {}
    void log_assert(const doctest::AssertData&) override {}
    void log_message(const doctest::MessageData&) override {}
    void test_case_skipped(const doctest::TestCaseData&) override {}
};
REGISTER_LISTENER("end", 1, End);
Vec3 minus(Vec3 a, Vec3 b) { return {a.x - b.x, a.y - b.y, a.z - b.z}; }
Vec3 cross(Vec3 a, Vec3 b) { return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x}; }
Vec3 unit(Vec3 a) {
    const float s = 1 / std::sqrt(a.x * a.x + a.y * a.y + a.z * a.z);
    return {a.x * s, a.y * s, a.z * s};
}
}  // namespace

rhi::Device& device() { return context().device; }
render::Renderer& renderer() { return *context().renderer; }

EntityId Stage::add(std::initializer_list<std::pair<std::string_view, std::string_view>> components, EntityId parent) {
    const EntityId id = ok(world.create({}, parent));
    for (const auto& [name, json] : components) patch(id, name, json);
    return id;
}
void Stage::patch(EntityId id, std::string_view component, std::string_view json) { ok(world.patch(id, component, ok(parse_json(json)))); }
std::shared_ptr<const render::RenderScene> Stage::extract(std::uint64_t tick) { return extractor.extract(world, world.revision(), tick); }
std::shared_ptr<const render::RenderScene> Stage::running(std::uint64_t tick) { return extractor.extract(world, world.revision(), tick, nullptr, static_cast<double>(tick) / 60); }

render::RenderCamera look(Vec3 from, Vec3 at, float fov_y_degrees) {
    const Vec3 back = unit(minus(from, at)), right = unit(cross(std::fabs(back.y) > 0.999f ? Vec3{0, 0, -1} : Vec3{0, 1, 0}, back)), up = cross(back, right);
    render::RenderCamera c;
    c.transform.m = {right.x, right.y, right.z, 0, up.x, up.y, up.z, 0, back.x, back.y, back.z, 0, from.x, from.y, from.z, 1};
    c.previous_transform = c.transform;
    c.fov_y = fov_y_degrees * 0.01745329252f;
    return c;
}

render::RenderResult draw(const std::shared_ptr<const render::RenderScene>& scene, const render::RenderCamera& camera, std::vector<Buffer> buffers,
                          const std::function<void(render::RenderRequest&)>& change) {
    render::RenderRequest request{.scene = scene, .camera = camera, .width = 256, .height = 256, .frames = 1, .ev100 = camera.ev100.value_or(12.0f), .buffers = std::move(buffers)};
    if (change) change(request);
    return ok(renderer().render(request));
}

Vec3 pixel(const render::Image& image, std::uint32_t x, std::uint32_t y) {
    const std::size_t at = (std::size_t{y} * image.width + x) * image.channels;
    const auto c = [&](std::size_t i) { return i < image.channels ? image.values[at + i] : 0.0f; };
    return {c(0), c(1), c(2)};
}
Vec3 mean(const render::Image& image, std::uint32_t x, std::uint32_t y, std::uint32_t half) {
    Vec3 sum;
    for (std::uint32_t j = y - half; j <= y + half; ++j)
        for (std::uint32_t i = x - half; i <= x + half; ++i) {
            const Vec3 v = pixel(image, i, j);
            sum = {sum.x + v.x, sum.y + v.y, sum.z + v.z};
        }
    const float n = static_cast<float>((2 * half + 1) * (2 * half + 1));
    return {sum.x / n, sum.y / n, sum.z / n};
}
namespace {
// Not in the repository, so a fresh checkout lacks the folder.
std::filesystem::path output(const std::string& name) {
    const std::filesystem::path folder = AETHER_TEST_OUTPUT_DIR;
    std::filesystem::create_directories(folder);
    return folder / (name + ".png");
}
}  // namespace

double live_ms(Stage& s, const render::RenderCamera& camera, const render::Settings& settings, std::uint64_t tick, int pictures) {
    constexpr int kFirst = 24;  // until what is gathered over time costs what it always will
    std::vector<double> times;
    for (int i = 0; i < pictures + kFirst; ++i) {
        const auto r = ok(renderer().live({.scene = s.running(tick + static_cast<std::uint64_t>(i)), .camera = camera, .width = 1920, .height = 1080, .ev100 = 5.0f, .settings = settings, .cut = i == 0}));
        ok(device().wait_idle());  // each alone: overlapping ones wait for each other. finish_live would end the film, and every picture were a first one
        times.insert(times.end(), r.gpu_ms.begin(), r.gpu_ms.end());
    }
    const auto last = ok(renderer().finish_live()).gpu_ms;
    times.insert(times.end(), last.begin(), last.end());
    REQUIRE(times.size() == static_cast<std::size_t>(pictures + kFirst));
    times.erase(times.begin(), times.begin() + kFirst);
    std::ranges::nth_element(times, times.begin() + pictures / 2);
    return times[static_cast<std::size_t>(pictures / 2)];
}
void save(const render::Image& image, std::string_view name, float ev100) {
    const auto rgba = render::to_display(image, ev100, render::ToneCurve::filmic);
    ok(platform::write_file_atomic(output(std::string(name)), render::encode_png(image.width, image.height, rgba)));
}

render::Pixels decode_png(std::string_view file) {
    const auto u8 = [&](std::size_t i) { return static_cast<std::uint8_t>(file[i]); };
    const auto u32 = [&](std::size_t i) { return std::uint32_t{u8(i)} << 24 | std::uint32_t{u8(i + 1)} << 16 | std::uint32_t{u8(i + 2)} << 8 | u8(i + 3); };
    REQUIRE(file.size() > 45);
    REQUIRE(file.substr(0, 8) == "\x89PNG\r\n\x1a\n");
    render::Pixels out;
    std::size_t channels = 0;
    std::string packed;
    for (std::size_t i = 8; i + 12 <= file.size();) {
        const std::size_t size = u32(i);
        const std::string_view type = file.substr(i + 4, 4);
        REQUIRE(i + 12 + size <= file.size());
        REQUIRE(u32(i + 8 + size) == crc32(0, reinterpret_cast<const Bytef*>(file.data() + i + 4), static_cast<uInt>(size + 4)));
        if (type == "IHDR") {
            out.width = u32(i + 8), out.height = u32(i + 12);
            REQUIRE(u8(i + 16) == 8);
            channels = u8(i + 17) == 6 ? 4 : 3;
        } else if (type == "IDAT") {
            packed += file.substr(i + 8, size);
        }
        i += 12 + size;
    }
    const std::size_t stride = out.width * channels;
    std::vector<std::uint8_t> rows((stride + 1) * out.height), before(stride), row(stride);
    uLongf length = static_cast<uLongf>(rows.size());
    REQUIRE(uncompress(rows.data(), &length, reinterpret_cast<const Bytef*>(packed.data()), static_cast<uLong>(packed.size())) == Z_OK);
    REQUIRE(length == rows.size());
    out.rgba.resize(std::size_t{out.width} * out.height * 4, 255);
    for (std::size_t y = 0; y < out.height; ++y) {
        const std::uint8_t* in = &rows[y * (stride + 1)];
        for (std::size_t x = 0; x < stride; ++x) {
            const int a = x >= channels ? row[x - channels] : 0, b = before[x], c = x >= channels ? before[x - channels] : 0;
            const int p = a + b - c, pa = std::abs(p - a), pb = std::abs(p - b), pc = std::abs(p - c);
            const int guess[5] = {0, a, b, (a + b) / 2, pa <= pb && pa <= pc ? a : pb <= pc ? b : c};
            REQUIRE(in[0] < 5);
            row[x] = static_cast<std::uint8_t>(in[x + 1] + guess[in[0]]);
            out.rgba[(y * out.width + x / channels) * 4 + x % channels] = row[x];
        }
        before = row;
    }
    return out;
}

void check_reference(const render::Pixels& image, const std::string& name, double mean, double share) {
    const auto path = std::filesystem::path(AETHER_TEST_REFERENCE_DIR) / (name + ".png");
    const auto encoded = render::encode_png(image.width, image.height, image.rgba);
    ok(platform::write_file_atomic(output(name), encoded));
    if (std::getenv("AETHER_UPDATE_REFERENCES")) {
        ok(platform::write_file_atomic(path, encoded));
        MESSAGE("wrote ", path.string());
        return;
    }
    const render::Pixels expected = decode_png(ok(platform::read_file(path)));
    REQUIRE(expected.width == image.width);
    REQUIRE(expected.height == image.height);
    double sum = 0;
    std::size_t over = 0;
    for (std::size_t i = 0; i < image.rgba.size(); ++i) {
        const int d = std::abs(int{image.rgba[i]} - int{expected.rgba[i]});
        sum += d;
        over += d > 12;
    }
    const double n = static_cast<double>(image.rgba.size()) * 3 / 4;
    CAPTURE(name);
    CHECK(sum / n <= mean);
    CHECK(static_cast<double>(over) / n <= share);
}

}  // namespace test
