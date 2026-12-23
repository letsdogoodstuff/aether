// Random and mutated requests against the engine and the socket. Run under asan and ubsan.
// AETHER_FUZZ_SEED and AETHER_FUZZ_ITERATIONS reproduce or extend a run.

#include <cstdlib>
#include <random>

#include "aether/nexus/registry.h"
#include "aether/scene/schema.h"
#include "aether/scene/serialize.h"
#include "harness.h"

using namespace test;
using namespace std::chrono_literals;

namespace {

std::uint64_t setting(const char* name, std::uint64_t fallback) {
    const char* value = std::getenv(name);
    return value ? std::strtoull(value, nullptr, 10) : fallback;
}

struct Fuzzer {
    std::mt19937_64 random;
    std::size_t below(std::size_t n) { return static_cast<std::size_t>(random() % n); }
    bool chance(int percent) { return below(100) < static_cast<std::size_t>(percent); }

    template <class T>
    const T& pick(const std::vector<T>& list) {
        return list[below(list.size())];
    }

    Json scalar() {
        static const std::vector<std::string> words{
            "", "/", "/a", "/a/b", "/a//b", "..", "$x", "$y", "e_0000000000000001", "e_0000000000000002",
            "e_ffffffffffffffff", "e_0000000000000000", "t_1", "t_2", "t_999", "current", "v", "a", "name*?",
            "Transform", "Name", "Material", "Material.roughness", "Transform.position.x", "PointLight", "world",
            "running", "local", "eq", "contains", "#ffffff", "#zzzzzz", "\xc3\xa9", std::string(300, 'n'),
            std::string("a\0b", 3)};
        static const std::vector<double> numbers{0, 1, -1, 2, 3, 5, 0.5, 1.7, 100, 200, 201, 100000, 100001,
                                                 1e9, -1e9, 1e39, 1e308, 9e15, 4294967296.0};
        switch (below(6)) {
            case 0: return Json();
            case 1: return Json(chance(50));
            case 2: return Json(pick(numbers));
            case 3: return Json(static_cast<std::int64_t>(below(2000)) - 1000);
            case 4: return Json(std::uint64_t{random()});
            default: return Json(pick(words));
        }
    }

    Json value(int depth) {
        if (depth <= 0 || chance(55)) return scalar();
        if (chance(50)) {
            Json out = Json::make_array();
            const std::size_t n = below(5);
            for (std::size_t i = 0; i < n; ++i) out.push(value(depth - 1));
            return out;
        }
        static const std::vector<std::string> keys{
            "op", "entity", "parent", "path", "set", "patch", "as", "count", "area", "center", "radius", "size",
            "source", "seed", "name", "ops", "txn", "id", "deg", "rad", "srgb", "Transform", "Name", "Material",
            "PointLight", "Camera", "position", "rotation", "scale", "value", "roughness", "field", "min", "max"};
        Json out = Json::make_object();
        const std::size_t n = below(5);
        for (std::size_t i = 0; i < n; ++i) out.set(pick(keys), value(depth - 1));
        return out;
    }

    // A value that mostly fits the shape, so that requests reach the handlers.
    Json fitting(const Shape& shape, int depth) {
        if (chance(12)) return value(3);
        static const std::vector<std::string> refs{"/a", "/a/b", "/c", "$x", "$y", "e_0000000000000001",
                                                   "e_0000000000000003"};
        switch (shape.kind) {
            case ShapeKind::boolean: return Json(chance(50));
            case ShapeKind::integer:
            case ShapeKind::number: {
                const double low = shape.min.value_or(-10);
                return Json(static_cast<std::int64_t>(low) + static_cast<std::int64_t>(below(20)));
            }
            case ShapeKind::string:
                if (!shape.values.empty()) return Json(pick(shape.values));
                return chance(70) ? Json(pick(refs)) : scalar();
            case ShapeKind::component_name: {
                const auto schemas = scene::component_schemas();
                return Json(schemas[below(schemas.size())].name);
            }
            case ShapeKind::components: {
                Json out = Json::make_object();
                const auto schemas = scene::component_schemas();
                const std::size_t n = below(3);
                for (std::size_t i = 0; i < n; ++i) {
                    const scene::ComponentSchema& c = schemas[below(schemas.size())];
                    Json fields = Json::make_object();
                    for (const scene::FieldSchema& f : c.fields) {
                        if (chance(25)) fields.set(f.name, field_value());
                    }
                    out.set(c.name, std::move(fields));
                }
                return out;
            }
            case ShapeKind::array: {
                Json out = Json::make_array();
                const std::size_t n = shape.min && chance(80) ? static_cast<std::size_t>(*shape.min) : below(4);
                for (std::size_t i = 0; i < n && !shape.items.empty(); ++i) {
                    out.push(shape.items[0].kind == ShapeKind::map ? operation() : fitting(shape.items[0], depth - 1));
                }
                return out;
            }
            case ShapeKind::object: {
                Json out = Json::make_object();
                for (const Field& f : shape.fields) {
                    if (f.required ? chance(96) : chance(30)) out.set(f.name, fitting(f.shape, depth - 1));
                }
                return out;
            }
            case ShapeKind::map: return operation();
            case ShapeKind::any: return chance(60) ? Json(pick(refs)) : value(2);
        }
        return Json();
    }

    Json field_value() {
        switch (below(5)) {
            case 0: return Json(Json::Array{scalar(), scalar(), scalar()});
            case 1: return Json(Json::Array{1, 0, 1});
            case 2: return Json(Json::Object{{"deg", chance(50) ? Json(45) : Json(Json::Array{0, 90, 0})}});
            default: return scalar();
        }
    }

    Json operation() {
        const OpSpec& op = pick(scene_ops());
        Json out = fitting(op.args, 2);
        if (!out.as_object()) return out;
        out.set("op", op.name);
        return out;
    }

    Json request() {
        // Capture and window commands drive a GPU and record in real time; their own tests cover them.
        const CommandSpec* picked = &pick(builtin_registry().all());
        while (picked->name.starts_with("capture") || picked->name.starts_with("window")) {
            picked = &pick(builtin_registry().all());
        }
        const CommandSpec& spec = *picked;
        Json out = Json::make_object();
        out.set("id", below(10)).set("cmd", chance(97) ? Json(spec.name) : scalar());
        out.set("args", fitting(spec.args, 3));
        if (chance(20) && spec.in_txn) out.set("txn", "t_" + std::to_string(1 + below(30)));
        if (chance(8) && spec.dry_run) out.set("dry_run", true);
        if (chance(3)) out.set("session", chance(50) ? Json("other") : scalar());
        if (chance(2)) out.set("timeout_ms", scalar());
        return out;
    }

    void mangle(std::string& text) {
        const std::size_t edits = 1 + below(8);
        for (std::size_t i = 0; i < edits && !text.empty(); ++i) {
            const std::size_t where = below(text.size());
            switch (below(4)) {
                case 0: text[where] = static_cast<char>(random()); break;
                case 1: text.erase(where, 1 + below(20)); break;
                case 2: text.insert(where, text.substr(below(text.size()), below(40))); break;
                default: text.resize(where); break;
            }
        }
    }
};

}  // namespace

TEST_CASE("acceptance 5: fuzzed requests never crash the engine, and the world stays valid") {
    const std::uint64_t seed = setting("AETHER_FUZZ_SEED", 1);
    const std::uint64_t iterations = setting("AETHER_FUZZ_ITERATIONS", 20'000);
    Fuzzer fuzz{std::mt19937_64(seed)};
    TempDir dir;
    Engine engine({.project = dir.path, .max_batch_ops = 200, .max_entities = 500, .max_transactions = 4,
                   .txn_timeout = 1ms});
    std::size_t succeeded = 0;
    for (std::uint64_t i = 0; i < iterations; ++i) {
        const Json request = fuzz.request();
        const auto started = std::chrono::steady_clock::now();
        const Json response = engine.handle(1 + fuzz.below(3), request);
        // The world here is tiny, so a slow request is a loop that should not exist.
        if (std::chrono::steady_clock::now() - started > 5s) FAIL("slow request: " << write_json(request));
        succeeded += ok(response) ? 1u : 0u;
        if (str(response, "error.code") == "internal") {
            FAIL("internal error for " << write_json(request) << " -> " << write_json(response));
        }
        if (i % 97 == 0) engine.disconnect(1 + fuzz.below(3));
        if (i % 41 == 0) engine.advance(std::chrono::steady_clock::now());
        if (i % 500 == 0) {
            // What is there must survive a save and load unchanged.
            const std::string text = scene::save_scene(engine.authored()).value();
            auto loaded = scene::load_scene(text);
            REQUIRE_MESSAGE(loaded, loaded.error().front().message);
            REQUIRE(scene::save_scene(*loaded).value() == text);
        }
    }
    MESSAGE("seed ", seed, ": ", iterations, " requests, ", succeeded, " succeeded, ", engine.authored().size(),
            " entities at the end");
    CHECK(succeeded > iterations / 20);
}

TEST_CASE("fuzzed bytes on the socket") {
    const std::uint64_t seed = setting("AETHER_FUZZ_SEED", 1);
    Fuzzer fuzz{std::mt19937_64(seed + 1)};
    TestServer server({.max_request_bytes = 1 << 16, .stall_timeout = 200ms}, {.max_batch_ops = 100});
    Rpc health = server.connect();
    for (int round = 0; round < 300; ++round) {
        auto client = Client::connect(server.socket());
        REQUIRE(client);
        const int messages = 1 + static_cast<int>(fuzz.below(6));
        for (int m = 0; m < messages; ++m) {
            std::string payload = write_json(fuzz.request());
            if (fuzz.chance(70)) fuzz.mangle(payload);
            std::string bytes = encode_frame(payload);
            if (fuzz.chance(15)) fuzz.mangle(bytes);  // the header too
            if (!client->send_raw(bytes)) break;
        }
        if (fuzz.chance(50)) (void)client->receive(5ms);
        if (round % 50 == 0) REQUIRE_OK(health("status"));
    }
    REQUIRE_OK(health("status"));
}
