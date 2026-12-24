// Mutation fuzzing of the importer and the cooked reader. Apple clang ships no libFuzzer, so this is a
// seeded loop: every run with the same seed tries the same inputs. AETHER_FUZZ_SECONDS sets the time per
// target, AETHER_FUZZ_SEED the seed. Run under asan.

#include <doctest/doctest.h>

#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <random>

#include "aether/assets/cooked.h"
#include "aether/assets/import.h"
#include "aether/assets/material.h"
#include "aether/assets/texture.h"
#include "hash.h"
#include "gltf_builder.h"

using namespace aether;
using namespace aether::assets;
using test::Gltf;
using test::json;
using test::ok;

namespace {

double seconds() {
    const char* value = std::getenv("AETHER_FUZZ_SECONDS");
    return value ? std::atof(value) : 2.0;
}
std::uint64_t seed() {
    const char* value = std::getenv("AETHER_FUZZ_SEED");
    return value ? std::strtoull(value, nullptr, 10) : 1;
}

using Rng = std::mt19937_64;
std::size_t below(Rng& rng, std::size_t n) { return n == 0 ? 0 : rng() % n; }

template <class String>
void mutate_bytes(String& data, Rng& rng) {
    static constexpr std::uint32_t interesting[] = {0, 1, 2, 3, 4, 0x7F, 0x80, 0xFF, 0x100, 0xFFFF, 0x10000,
                                                    0x7FFFFFFF, 0x80000000, 0xFFFFFFFF, 0xFFFFFFF0, 0x7FC00000, 0x7F800000};
    for (std::size_t n = 1 + below(rng, rng() % 4 == 0 ? 16 : 3); n > 0 && !data.empty(); --n) {
        const std::size_t at = below(rng, data.size());
        switch (below(rng, 6)) {
            case 0: data[at] = static_cast<char>(data[at] ^ (1 << below(rng, 8))); break;
            case 1: data[at] = static_cast<char>(rng()); break;
            case 2: {
                const std::uint32_t v = interesting[below(rng, std::size(interesting))];
                std::memcpy(data.data() + at, &v, std::min<std::size_t>(4, data.size() - at));
                break;
            }
            case 3: data.erase(at, 1 + below(rng, 64)); break;
            case 4: data.insert(at, data.substr(below(rng, data.size()), 1 + below(rng, 64))); break;
            default: data.resize(at); break;
        }
    }
}

// Changes values and keys inside the parsed document, so that mutants stay valid JSON and reach the
// converter rather than stopping at the parser.
void mutate_json(Json& value, Rng& rng) {
    if (const auto* object = value.as_object(); object && !object->empty()) {
        Json::Object copy = *object;
        const std::size_t at = below(rng, copy.size());
        if (below(rng, 20) == 0) copy.erase(copy.begin() + static_cast<std::ptrdiff_t>(at));
        else mutate_json(copy[at].second, rng);
        value = Json(std::move(copy));
    } else if (const auto* array = value.as_array(); array && !array->empty()) {
        Json::Array copy = *array;
        const std::size_t at = below(rng, copy.size());
        if (below(rng, 12) == 0) copy.push_back(Json(copy[at]));
        else if (below(rng, 20) == 0) copy.erase(copy.begin() + static_cast<std::ptrdiff_t>(at));
        else mutate_json(copy[at], rng);
        value = Json(std::move(copy));
    } else if (const auto number = value.as_number()) {
        static constexpr double values[] = {-1, 0, 1, 2, 3, 4, 7, 16, 64, 255, 4096, 65536, 16777216, 4294967295.0,
                                            9007199254740993.0, 1e38, -1e38, 0.5};
        if (below(rng, 3) == 0) {
            value = Json(static_cast<std::int64_t>(std::clamp(*number, -1e15, 1e15)) + static_cast<std::int64_t>(below(rng, 9)) - 4);
        }
        else if (const double v = values[below(rng, std::size(values))]; v == std::floor(v) && v >= 0 && v < 1e18) {
            value = Json(static_cast<std::uint64_t>(v));
        } else {
            value = Json(v);
        }
    } else if (value.as_string()) {
        static constexpr const char* words[] = {"", "VEC2", "VEC3", "VEC4", "MAT4", "SCALAR", "MASK", "BLEND",
                                                "rotation", "weights", "CUBICSPLINE", "point", "spot", "orthographic",
                                                "../x", "data:;base64,AAAA", "data:image/png;base64,iVBORw0KGgo=", "a.bin",
                                                "data:", "file:///etc/passwd", "%", "KHR_lights_punctual"};
        value = Json(words[below(rng, std::size(words))]);
    } else {
        value = Json(below(rng, 1000));
    }
}

// A document that exercises every part of the converter.
Gltf rich() {
    Gltf g;
    g.doc.set("extensionsUsed", json(R"(["KHR_lights_punctual","KHR_texture_transform"])"));
    g.doc.set("extensions", json(R"({"KHR_lights_punctual":{"lights":[{"type":"spot","spot":{}},{"type":"point","range":3}]}})"));
    const std::string image = test::png(4, 4, std::vector<std::uint8_t>(64, 90));
    g.add("images", json(R"({"uri":"data:image/png;base64,)" + test::base64(image) + R"("})"));
    Json view = Json::make_object();
    view.set("bufferView", g.view(image.data(), image.size()));
    view.set("mimeType", "image/png");
    g.add("images", view);
    g.add("samplers", json(R"({"wrapS":33071})"));
    g.add("textures", json(R"({"source":0,"sampler":0})"));
    g.add("textures", json(R"({"source":1})"));
    g.add("materials", json(R"({"alphaMode":"MASK","pbrMetallicRoughness":{"baseColorTexture":{"index":0,
      "extensions":{"KHR_texture_transform":{"offset":[0.5,0],"rotation":1}}},"metallicRoughnessTexture":{"index":1}},
      "normalTexture":{"index":1},"emissiveFactor":[1,1,1],"emissiveTexture":{"index":0}})"));
    test::add_grid(g, test::grid(9), 0, "a");
    test::add_grid(g, test::grid(2), 0, "b", false);
    g.add("cameras", json(R"({"type":"perspective","perspective":{"yfov":1,"znear":0.1,"zfar":10}})"));
    g.add("nodes", json(R"({"children":[0,1],"camera":0,"skin":0,"matrix":[1,0,0,0,0,1,0,0,0,0,1,0,0,0,0,1]})"));
    g.add("nodes", json(R"({"translation":[1,2,3],"rotation":[0,0,0,1],"scale":[1,1,1],"extensions":{"KHR_lights_punctual":{"light":0}}})"));
    g.add("scenes", json(R"({"nodes":[2,3]})"));
    std::vector<float> matrices(32, 1.0f);
    Json skin = json(R"({"joints":[0,1],"skeleton":2})");
    skin.set("inverseBindMatrices", g.accessor(matrices, "MAT4", 16));
    g.add("skins", skin);
    Json sampler = Json::make_object();
    sampler.set("input", g.accessor(std::vector<float>{0, 1}, "SCALAR", 1));
    sampler.set("output", g.accessor(std::vector<float>{0, 0, 0, 0, 1, 0}, "VEC3", 3));
    Json animation = json(R"({"channels":[{"sampler":0,"target":{"node":1,"path":"translation"}}]})");
    animation.set("samplers", Json(Json::Array{sampler}));
    g.add("animations", animation);
    return g;
}

ImportLimits tight() {
    ImportLimits limits;
    limits.max_decoded_bytes = 4 << 20;
    limits.max_texture_bytes = 4 << 20;
    limits.max_image_dimension = 512;
    limits.max_items = 2000;
    return limits;
}

}  // namespace

TEST_CASE("fuzz the importer") {
    Gltf base = rich();
    const std::string glb = base.glb();
    const std::string text = base.embedded();
    ok(import_source({SourceKind::gltf, "m.glb", platform::LargeString(std::string_view(glb)), {}, {}}));
    Gltf external = rich();
    const std::string external_text = external.text("a.bin");
    const std::string png = test::png(7, 5, std::vector<std::uint8_t>(140, 33));

    Rng rng(seed());
    std::size_t cases = 0, imported = 0;
    const auto end = std::chrono::steady_clock::now() + std::chrono::duration<double>(seconds());
    while (std::chrono::steady_clock::now() < end) {
        SourceBundle bundle{SourceKind::gltf, "m.gltf", {}, {}, {}};
        switch (below(rng, 8)) {
            case 0: bundle.bytes = glb, mutate_bytes(bundle.bytes, rng); break;
            case 1: bundle.bytes = text, mutate_bytes(bundle.bytes, rng); break;
            case 2:
                bundle.bytes = external_text;
                bundle.files["a.bin"] = external.bin;
                mutate_bytes(bundle.files["a.bin"], rng);
                break;
            case 3: bundle.kind = SourceKind::image, bundle.path = "i.png", bundle.bytes = png, mutate_bytes(bundle.bytes, rng); break;
            default: {
                Gltf mutant = base;
                for (std::size_t n = 1 + below(rng, 3); n > 0; --n) mutate_json(mutant.doc, rng);
                bundle.bytes = rng() % 2 ? mutant.glb() : mutant.embedded();
                break;
            }
        }
        auto model = import_source(bundle, {}, tight());
        ++cases;
        if (model) {
            ++imported;
            // Whatever imports must be a consistent model.
            const auto checked = check_model(*model);
            if (!checked) FAIL(checked.error().front().message, " case ", cases);
        } else {
            REQUIRE_FALSE(model.error().empty());
        }
    }
    std::printf("importer: %zu cases, %zu imported, seed %llu\n", cases, imported, static_cast<unsigned long long>(seed()));
}

TEST_CASE("fuzz the cooked reader") {
    Gltf base = rich();
    Model model = ok(import_source({SourceKind::gltf, "m.glb", platform::LargeString(std::string_view(base.glb())), {}, {}}));
    ok(compress_textures(model, TextureCompression::fast));  // so that block data is mutated too
    const std::string cooked(std::string_view(write_cooked(model, "0123456789abcdef")));
    Rng rng(seed() + 1);
    std::size_t cases = 0, accepted = 0;
    const auto end = std::chrono::steady_clock::now() + std::chrono::duration<double>(seconds());
    while (std::chrono::steady_clock::now() < end) {
        std::string data = cooked;
        mutate_bytes(data, rng);
        // Mostly repair size and checksum, so that the content itself is what gets tested.
        if (data.size() >= 28 && rng() % 10 != 0) {
            const std::uint64_t size = data.size() - 28;
            const std::uint64_t sum = xxh64(std::string_view(data).substr(28));
            std::memcpy(data.data() + 12, &size, 8);
            std::memcpy(data.data() + 20, &sum, 8);
        }
        const auto back = read_cooked(data);
        ++cases;
        if (back) {
            ++accepted;
            // Damaged blocks that pass validation must still decode safely.
            for (const MaterialData& m : back->model.materials) {
                (void)sample_hit_material(m, back->model.textures, {0.3f, 0.7f}, {0.9f, 0.1f});
            }
            const auto again = read_cooked(write_cooked(back->model, back->key));
            REQUIRE(again.has_value());
        }
    }
    std::printf("cooked reader: %zu cases, %zu accepted, seed %llu\n", cases, accepted, static_cast<unsigned long long>(seed()));
}
