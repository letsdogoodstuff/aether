// Stands in for Unity: a command queue of its own on the same device and the calls that Unity makes, without a window.
//   aether_unity_host SHADERS ROOM OUT_PREFIX PHASE...   PHASE: name,key=value,...
// ROOM is the text file that Unity's side reads, too.
#import <Metal/Metal.h>

#include <IUnityGraphicsMetal.h>
#include <IUnityInterface.h>

#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <map>
#include <numbers>
#include <sstream>
#include <string>
#include <vector>

#include "aether/render/image.h"
#include "aether_unity.h"

namespace {

constexpr std::uint32_t kWidth = 1920, kHeight = 1080;
id<MTLDevice> device;
id<MTLCommandQueue> queue;
id<MTLCommandBuffer> buffer;
id<MTLRenderCommandEncoder> encoder;
IUnityGraphicsMetalV2 metal;

double now() { return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count(); }
void end_encoder() {
    [encoder endEncoding];
    encoder = nil;
}
id<MTLCommandBuffer> commit() {
    end_encoder();
    const id<MTLCommandBuffer> done = buffer;
    [done commit];
    buffer = [queue commandBuffer];
    return done;
}
IUnityInterface* find(unsigned long long high, unsigned long long) { return high == 0xF58857784FEF46ECULL ? &metal : nullptr; }

struct Thing {
    std::string kind, name;
    std::map<std::string, std::vector<float>> values;
    float at(const std::string& key, float otherwise, std::size_t i = 0) const {
        const auto it = values.find(key);
        return it == values.end() || i >= it->second.size() ? otherwise : it->second[i];
    }
};
std::vector<Thing> read_room(const char* path) {
    std::vector<Thing> out;
    std::ifstream file(path);
    for (std::string line; std::getline(file, line);) {
        std::istringstream words(line);
        Thing t;
        if (!(words >> t.kind >> t.name) || t.kind[0] == '#') continue;
        for (std::string word; words >> word;) {
            const auto equal = word.find('=');
            std::istringstream numbers(word.substr(equal + 1));
            for (std::string n; std::getline(numbers, n, ',');) t.values[word.substr(0, equal)].push_back(std::strtof(n.c_str(), nullptr));
        }
        out.push_back(std::move(t));
    }
    return out;
}

// As Matrix4x4.TRS with Quaternion.Euler(x, y, z): z first, then x, then y, in a left-handed space.
AetherMatrix trs(const Thing& t, float shift = 0) {
    const float rad = std::numbers::pi_v<float> / 180;
    const float x = t.at("euler", 0, 0) * rad, y = t.at("euler", 0, 1) * rad, z = t.at("euler", 0, 2) * rad;
    const float cx = std::cos(x), sx = std::sin(x), cy = std::cos(y), sy = std::sin(y), cz = std::cos(z), sz = std::sin(z);
    const float r[9] = {cy * cz + sy * sx * sz, cz * sy * sx - cy * sz, cx * sy, cx * sz, cx * cz, -sx, cy * sx * sz - cz * sy, cy * cz * sx + sy * sz, cy * cx};
    AetherMatrix m{};
    for (std::size_t column = 0; column < 3; ++column)
        for (std::size_t row = 0; row < 3; ++row) m.m[column * 4 + row] = r[row * 3 + column] * t.at("size", 1, column);
    m.m[12] = t.at("pos", 0, 0) + shift;
    m.m[13] = t.at("pos", 0, 1);
    m.m[14] = t.at("pos", 0, 2);
    m.m[15] = 1;
    return m;
}

std::uint32_t add_box() {
    std::vector<float> positions, normals;
    std::vector<std::uint32_t> indices;
    for (int face = 0; face < 6; ++face) {
        const int axis = face / 2, u = (axis + 1) % 3, v = (axis + 2) % 3;
        const float side = face % 2 != 0 ? 1.0f : -1.0f;
        const auto first = static_cast<std::uint32_t>(positions.size() / 3);
        for (int corner = 0; corner < 4; ++corner) {
            float p[3], n[3]{};
            p[axis] = side / 2;
            p[u] = (corner == 1 || corner == 2) ? 0.5f : -0.5f;
            p[v] = corner >= 2 ? 0.5f : -0.5f;
            n[axis] = side;
            positions.insert(positions.end(), p, p + 3);
            normals.insert(normals.end(), n, n + 3);
        }
        // Clockwise from outside in a left-handed space is the same order as counter-clockwise in a right-handed one.
        if (side > 0) indices.insert(indices.end(), {first, first + 1, first + 2, first, first + 2, first + 3});
        else indices.insert(indices.end(), {first, first + 2, first + 1, first, first + 3, first + 2});
    }
    const std::uint32_t part[2] = {0, static_cast<std::uint32_t>(indices.size())};
    return static_cast<std::uint32_t>(aether_add_mesh("box", positions.data(), normals.data(), static_cast<std::uint32_t>(positions.size() / 3), indices.data(), part[1], part, 1));
}
std::uint32_t add_sphere() {
    constexpr std::uint32_t rings = 32, sectors = 64;
    std::vector<float> positions, normals;
    std::vector<std::uint32_t> indices;
    for (std::uint32_t r = 0; r <= rings; ++r)
        for (std::uint32_t s = 0; s <= sectors; ++s) {
            const float a = static_cast<float>(r) / rings * std::numbers::pi_v<float>, b = static_cast<float>(s) / sectors * 2 * std::numbers::pi_v<float>;
            const float n[3] = {std::sin(a) * std::cos(b), std::cos(a), std::sin(a) * std::sin(b)};
            for (const float c : n) {
                normals.push_back(c);
                positions.push_back(c / 2);
            }
        }
    for (std::uint32_t r = 0; r < rings; ++r)
        for (std::uint32_t s = 0; s < sectors; ++s) {
            const std::uint32_t a = r * (sectors + 1) + s, b = a + sectors + 1;
            indices.insert(indices.end(), {a, a + 1, b, b, a + 1, b + 1});
        }
    const std::uint32_t part[2] = {0, static_cast<std::uint32_t>(indices.size())};
    return static_cast<std::uint32_t>(aether_add_mesh("sphere", positions.data(), normals.data(), static_cast<std::uint32_t>(positions.size() / 3), indices.data(), part[1], part, 1));
}

constexpr const char* kShow = R"(
#include <metal_stdlib>
using namespace metal;
vertex float4 cover(uint n [[vertex_id]]) { return float4(n == 1 ? 3 : -1, n == 2 ? 3 : -1, 0, 1); }
fragment float4 show(float4 at [[position]], texture2d<float> from [[texture(0)]]) { return from.read(uint2(at.xy)); }
)";

}  // namespace

int main(int argc, char** argv) {
    if (argc < 5) return 64;
    @autoreleasepool {
        device = MTLCreateSystemDefaultDevice();
        queue = [device newCommandQueue];
        buffer = [queue commandBuffer];
        metal.MetalDevice = [] { return device; };
        metal.CommandQueue = [] { return queue; };
        metal.CurrentCommandBuffer = [] { return buffer; };
        metal.CurrentCommandEncoder = []() -> id<MTLCommandEncoder> { return encoder; };
        metal.EndCurrentCommandEncoder = end_encoder;
        metal.CommitCurrentCommandBuffer = commit;
        IUnityInterfaces interfaces{};
        interfaces.GetInterfaceSplit = find;
        UnityPluginLoad(&interfaces);
        if (aether_start(argv[1], kWidth, kHeight) == 0) {
            std::fprintf(stderr, "%s\n", aether_problem());
            return 1;
        }
        std::printf("%s\n", aether_about());

        NSError* error = nil;
        const id<MTLLibrary> library = [device newLibraryWithSource:@(kShow) options:nil error:&error];
        MTLRenderPipelineDescriptor* d = [MTLRenderPipelineDescriptor new];
        d.vertexFunction = [library newFunctionWithName:@"cover"];
        d.fragmentFunction = [library newFunctionWithName:@"show"];
        d.colorAttachments[0].pixelFormat = MTLPixelFormatRGBA8Unorm_sRGB;
        const id<MTLRenderPipelineState> show = [device newRenderPipelineStateWithDescriptor:d error:&error];
        MTLTextureDescriptor* screen_desc = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatRGBA8Unorm_sRGB width:kWidth height:kHeight mipmapped:NO];
        screen_desc.usage = MTLTextureUsageRenderTarget;
        screen_desc.storageMode = MTLStorageModePrivate;
        const id<MTLTexture> screen = [device newTextureWithDescriptor:screen_desc];
        const id<MTLBuffer> pixels = [device newBufferWithLength:kWidth * kHeight * 4 options:MTLResourceStorageModeShared];

        const std::vector<Thing> room = read_room(argv[2]);
        std::uint32_t box = add_box(), sphere = add_sphere();
        dispatch_semaphore_t under_way = dispatch_semaphore_create(3);
        std::uint64_t number = 1;
        for (int a = 4; a < argc; ++a) {
            std::string name;
            std::map<std::string, float> with;
            std::istringstream words(argv[a]);
            std::getline(words, name, ',');
            for (std::string w; std::getline(words, w, ',');) with[w.substr(0, w.find('='))] = std::strtof(w.c_str() + w.find('=') + 1, nullptr);
            const auto get = [&](const char* key, float otherwise) { return with.contains(key) ? with[key] : otherwise; };
            const auto whole = [&](const char* key, float otherwise) { return static_cast<std::uint32_t>(get(key, otherwise)); };
            // The last readback waited for both queues. Exercise recreation without launching another process.
            if (get("restart", 0) != 0) {
                aether_stop();
                for (std::uint32_t i = 0; i < aether_ring_size(); ++i)
                    if (aether_ring_texture(i) != nullptr) return 1;
                if (get("retry", 0) != 0) {
                    std::fprintf(stderr, "Checking recovery from an intentionally missing shader directory\n");
                    if (aether_start((std::string(argv[1]) + "/missing").c_str(), kWidth, kHeight) != 0 || !*aether_problem()) return 1;
                }
                if (!aether_start(argv[1], kWidth, kHeight) || *aether_problem() || !aether_ring_texture(0)) return 1;
                box = add_box();
                sphere = add_sphere();
                if (box != 0 || sphere != 1) return 1;
                number = 1;
            }
            const AetherOptions options{.work = whole("work", 2), .events = whole("events", 1), .split = whole("split", 0), .verify = whole("verify", 0), .loops = whole("loops", 0),
                                        .radiance = whole("radiance", 1), .resolution_scale = get("scale", 1), .look = whole("look", 0), .exposure = get("exposure", 1)};
            aether_set_options(&options);
            AetherStyleV1 style{};
            if (!aether_style_defaults_v1(&style, sizeof(style))) return 1;
            style.enabled = whole("stylized", 0);
            style.bands = whole("bands", static_cast<float>(style.bands));
            style.reflection_detail = get("detail", style.enabled != 0 && options.resolution_scale >= 0.999f ? 0.46f : 0.0f);
            if (!aether_set_style_v1(&style, sizeof(style))) {
                std::fprintf(stderr, "%s: invalid lighting style\n", name.c_str());
                return 1;
            }
            const double begun = now(), warm = static_cast<double>(get("warm", 2)), length = static_cast<double>(get("seconds", 5));
            const bool moves = get("move", 1) != 0;
            bool measuring = false;
            double last = begun, from = begun;
            std::uint64_t frames = 0;
            for (;;) {
                const double t = now();
                if (!measuring && t - begun > warm) {
                    aether_write_times("/dev/null");
                    // The first Metal pipeline compilation can outlast an entire warmup.
                    from = now();
                    frames = 0;
                    measuring = true;
                }
                if (measuring && t - from > length) break;
                @autoreleasepool {
                    std::vector<AetherInstance> instances;
                    std::vector<AetherSurface> surfaces;
                    std::vector<AetherLamp> lamps;
                    AetherView view{.fov_y = 60, .near_plane = 0.05f, .far_plane = 100, .seconds = static_cast<float>(t - last), .cut = 0};
                    last = t;
                    std::uint64_t entity = 0;
                    for (const Thing& thing : room) {
                        ++entity;
                        const float travel = thing.at("move", 0);
                        const AetherMatrix at = trs(thing, travel * std::sin((moves ? static_cast<float>(t - begun) : thing.at("still", 0)) * 1.5f));
                        const auto color = [&](const char* key, float* to, float by = 1) { for (std::size_t i = 0; i < 3; ++i) to[i] = thing.at(key, 0, i) * by; };
                        if (thing.kind == "box" || thing.kind == "sphere") {
                            AetherSurface s{.metallic = thing.at("metal", 0), .smoothness = thing.at("smooth", 0.2f)};
                            color("color", s.base_color);
                            color("emit", s.emission);
                            instances.push_back({.local_to_world = at, .entity = entity, .mesh = thing.kind == "box" ? box : sphere, .part = 0, .surface = static_cast<std::uint32_t>(surfaces.size()), .casts_shadows = 1});
                            surfaces.push_back(s);
                        } else if (thing.kind == "sun" || thing.kind == "lamp") {
                            AetherLamp l{.local_to_world = at, .entity = entity, .type = thing.kind == "sun" ? 0u : 1u, .casts_shadows = 1, .range = thing.at("range", 10), .radius = thing.at("radius", 0)};
                            color("color", l.color, thing.at("power", 1));
                            lamps.push_back(l);
                        } else if (thing.kind == "camera") {
                            view.local_to_world = at;
                            view.fov_y = thing.at("fov", 60);
                        } else if (thing.kind == "sky") {
                            color("color", view.sky);
                        }
                    }
                    aether_frame(number, &view, instances.data(), static_cast<std::uint32_t>(instances.size()), lamps.data(), static_cast<std::uint32_t>(lamps.size()), surfaces.data(),
                                 static_cast<std::uint32_t>(surfaces.size()));
                    dispatch_semaphore_wait(under_way, DISPATCH_TIME_FOREVER);
                    const AetherEvent event = aether_event();
                    event(AETHER_BEGIN, reinterpret_cast<void*>(number));
                    MTLRenderPassDescriptor* pass = [MTLRenderPassDescriptor renderPassDescriptor];
                    pass.colorAttachments[0].texture = screen;
                    pass.colorAttachments[0].loadAction = MTLLoadActionDontCare;
                    pass.colorAttachments[0].storeAction = MTLStoreActionStore;
                    encoder = [buffer renderCommandEncoderWithDescriptor:pass];
                    [encoder setRenderPipelineState:show];
                    [encoder setFragmentTexture:(__bridge id<MTLTexture>)aether_ring_texture(static_cast<std::uint32_t>(number % aether_ring_size())) atIndex:0];
                    [encoder drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:3];
                    end_encoder();
                    event(AETHER_END, reinterpret_cast<void*>(number));
                    [buffer addCompletedHandler:^(id<MTLCommandBuffer>) { dispatch_semaphore_signal(under_way); }];
                    commit();
                    ++number;
                    ++frames;
                }
            }
            const std::string to = std::string(argv[3]) + name;
            aether_write_times((to + ".csv").c_str());
            const id<MTLBlitCommandEncoder> blit = [buffer blitCommandEncoder];
            [blit copyFromTexture:screen sourceSlice:0 sourceLevel:0 sourceOrigin:MTLOriginMake(0, 0, 0) sourceSize:MTLSizeMake(kWidth, kHeight, 1) toBuffer:pixels destinationOffset:0
                 destinationBytesPerRow:kWidth * 4 destinationBytesPerImage:kWidth * kHeight * 4];
            [blit endEncoding];
            [commit() waitUntilCompleted];
            const std::string png = aether::render::encode_png(kWidth, kHeight, {static_cast<const std::uint8_t*>(pixels.contents), std::size_t{kWidth} * kHeight * 4});
            std::ofstream(to + ".png", std::ios::binary) << png;
            std::printf("%s: %llu frames, problem: '%s'\n", name.c_str(), static_cast<unsigned long long>(frames), aether_problem());
        }
        aether_stop();
        // A semaphore must have its first value again when it goes.
        for (int i = 0; i < 3; ++i) dispatch_semaphore_wait(under_way, DISPATCH_TIME_FOREVER);
        for (int i = 0; i < 3; ++i) dispatch_semaphore_signal(under_way);
    }
    return 0;
}
