#include "aether/scene/serialize.h"

#include <algorithm>
#include <format>
#include <utility>

#include "aether/scene/cloud_cover.h"

namespace aether::scene {
namespace {

constexpr std::string_view kFormat = "aether.scene";

Error invalid(std::string path, std::string message, const Json* got = nullptr) {
    Error out{.code = ErrorCode::invalid_value, .message = std::move(message), .path = std::move(path)};
    if (got) out.got = summarize(*got);
    return out;
}

std::optional<EntityId> read_id(const Json& json) {
    const std::string* text = json.as_string();
    return text ? parse_entity_id(*text) : std::nullopt;
}

// Until 2026-12-24 a SkyLight had `clouds`, the level of cloud_cover.h. It is read as the share that it covered, and never written.
std::optional<Json> with_cloud_cover(const Json& fields) {
    const Json* clouds = fields.find("clouds");
    const Json::Object* object = fields.as_object();
    if (!clouds || !object) return std::nullopt;
    Json::Object out;
    for (const auto& [key, value] : *object)
        if (key != "clouds") out.emplace_back(key, value);
    if (!fields.find("cloud_cover")) {
        const std::optional<double> level = clouds->as_number();  // what is no number from 0 to 1 is refused as it would be in the new field
        out.emplace_back("cloud_cover", level && *level >= 0 && *level <= 1 ? Json(static_cast<double>(cloud_share(static_cast<float>(*level)))) : *clouds);
    }
    return Json(std::move(out));
}

constexpr float kFormerRange = 54000;  // the air of every computed sky before version 3
// The default of SkyLight.diffuse before version 4. It was set after pictures of Unreal in which our own exposure had cut the light of the sky, and so was wrong
// (docs/architecture/validation.md). In those files nobody can tell it from a choice, so it becomes today's default. From version 4 on 0.75 is a choice.
constexpr float kFormerDiffuse = 0.75f;

// Problems are added to `errors`; a record with an unusable ID keeps ID 0.
EntityRecord read_record(const Json& json, const std::string& at, std::uint64_t version, Errors& errors) {
    EntityRecord out;
    const Json::Object* object = json.as_object();
    if (!object) {
        add_error(errors, invalid(at, "entity must be an object", &json));
        return out;
    }
    bool has_id = false;
    for (const auto& [key, value] : *object) {
        if (key == "id" || key == "parent") {
            const auto id = read_id(value);
            if (!id) add_error(errors, invalid(join_path(at, key), "not an entity ID", &value));
            if (key == "id") {
                has_id = true;
                out.id = id.value_or(EntityId{});
            } else {
                out.parent = id.value_or(EntityId{});
            }
        } else if (key == "components") {
            const std::string where = join_path(at, key);
            const Json::Object* components = value.as_object();
            if (!components) {
                add_error(errors, invalid(where, "components must be an object", &value));
                continue;
            }
            for (const auto& [name, fields] : *components) {
                const ComponentSchema* schema = find_component(name);
                if (!schema) {
                    add_error(errors, invalid(join_path(where, name), "unknown component"));
                    continue;
                }
                const std::optional<Json> renamed = schema->type == ComponentType::sky_light ? with_cloud_cover(fields) : std::nullopt;
                auto component = component_from_json(default_component(schema->type), renamed ? *renamed : fields, join_path(where, name));
                if (component) {
                    // Before there was automatic exposure for cameras, exposure_ev100 always held, 12 being what nobody had chosen.
                    if (auto* camera = std::get_if<Camera>(&*component); camera && version == 1 && fields.find("exposure_ev100") && !fields.find("manual_exposure"))
                        camera->manual_exposure = camera->exposure_ev100 != 12;
                    if (auto* sky = std::get_if<SkyLight>(&*component); sky && version == 1 && !fields.find("nits")) sky->nits = 5000;  // the default then
                    if (auto* sky = std::get_if<SkyLight>(&*component); sky && version < 3 && !fields.find("visual_range")) sky->visual_range = kFormerRange;
                    if (auto* sky = std::get_if<SkyLight>(&*component); sky && version < 4 && sky->diffuse == kFormerDiffuse) sky->diffuse = SkyLight{}.diffuse;
                    out.components.push_back(std::move(*component));
                } else {
                    for (Error& error : component.error()) add_error(errors, std::move(error));
                }
            }
        } else {
            add_error(errors, invalid(join_path(at, key), "unknown key"));
        }
    }
    if (!has_id) add_error(errors, invalid(join_path(at, "id"), "entity has no id"));
    return out;
}

// A sun makes a sky without a SkyLight too, and its air is then the default. Scenes from before version 3 keep theirs, on the sun's entity.
void keep_air(std::vector<EntityRecord>& records) {
    EntityRecord* sun = nullptr;
    for (EntityRecord& r : records)
        for (const ComponentValue& c : r.components) {
            if (std::holds_alternative<SkyLight>(c)) return;
            if (std::holds_alternative<DirectionalLight>(c) && !sun) sun = &r;
        }
    if (sun) sun->components.push_back(SkyLight{.visual_range = kFormerRange});
}

// In version 1, SkyLight.nits also was the brightness of a computed sky with the sun overhead, and 0 turned the sky off.
void upgrade_sky(std::vector<EntityRecord>& records) {
    constexpr float kNitsPerLux = 4656.0f / 100000;  // of the computed sky, whatever the height of the sun
    float sun = 0;
    for (const EntityRecord& r : records)
        for (const ComponentValue& c : r.components)
            if (const auto* light = std::get_if<DirectionalLight>(&c)) sun = std::max(sun, light->lux * (0.2126f * light->color.x + 0.7152f * light->color.y + 0.0722f * light->color.z));
    for (EntityRecord& r : records)
        for (ComponentValue& c : r.components)
            if (auto* sky = std::get_if<SkyLight>(&c)) {
                if (sky->nits == 0) sky->intensity = 0;
                else if (sun > 0 && sky->environment.empty()) sky->intensity = std::exchange(sky->nits, 0.0f) / (kNitsPerLux * sun);
            }
}

}  // namespace

Json record_to_json(const EntityRecord& record, Fields which) {
    Json::Object components;
    components.reserve(record.components.size());
    for (const ComponentValue& c : record.components) {
        components.emplace_back(std::string(schema_of(type_of(c)).name), component_to_json(c, which));
    }
    Json::Object out;
    out.emplace_back("id", to_string(record.id));
    if (record.parent) out.emplace_back("parent", to_string(record.parent));
    out.emplace_back("components", Json(std::move(components)));
    return Json(std::move(out));
}

Result<std::string> save_scene(const World& world, const JsonLimits& limits, Fields which) {
    return save_scene(world.snapshot(), world.next_id(), limits, which);
}

Result<std::string> save_scene(const Snapshot& snapshot, std::uint64_t next_id, const JsonLimits& limits, Fields which) {
    std::string out = std::format("{{\"format\":\"{}\",\"version\":{},\"next_id\":\"{}\",\"entities\":[", kFormat,
                                  kSceneFormatVersion, to_string(EntityId{next_id}));
    // One entity at a time, which keeps one entity per line and avoids a second copy of the scene.
    const char* separator = "\n";
    for (const auto& record : snapshot.records()) {
        out += separator;
        out += write_json(record_to_json(*record, which));
        separator = ",\n";
        if (out.size() > limits.max_bytes) break;
    }
    out += "\n]}\n";
    if (out.size() > limits.max_bytes) {
        return fail(ErrorCode::limit_exceeded,
                    std::format("the saved scene would exceed {} bytes and could not be loaded", limits.max_bytes));
    }
    return out;
}

Result<World> load_scene(std::string_view text, const JsonLimits& limits) {
    auto parsed = parse_json(text, limits);
    if (!parsed) return fail(std::move(parsed.error()));
    const Json& root = *parsed;
    if (!root.as_object()) return fail(invalid("", "a scene must be an object"));

    // Format and version first: the rest means nothing if they are wrong.
    const Json* format = root.find("format");
    if (!format || !format->as_string() || *format->as_string() != kFormat) {
        return fail(invalid("format", "not an Aether scene", format));
    }
    const Json* version = root.find("version");
    const std::uint64_t written = version ? version->as_uint().value_or(0) : 0;
    if (written < kOldestSceneFormat || written > kSceneFormatVersion) {
        Error error = invalid("version", "unsupported scene format version", version);
        error.hint = std::format("This build reads versions {} to {}", kOldestSceneFormat, kSceneFormatVersion);
        return fail(std::move(error));
    }

    Errors errors;
    for (const auto& [key, value] : *root.as_object()) {
        if (key != "format" && key != "version" && key != "next_id" && key != "entities") {
            add_error(errors, invalid(join_path("", key), "unknown key"));
        }
    }
    const Json* next = root.find("next_id");
    const auto next_id = next ? read_id(*next) : std::nullopt;
    if (!next_id) add_error(errors, invalid("next_id", "next_id must be an entity ID", next));
    const Json* entities = root.find("entities");
    const Json::Array* array = entities ? entities->as_array() : nullptr;
    if (!array) add_error(errors, invalid("entities", "entities must be an array", entities));

    // Refused before reading the records, which is the expensive part.
    if (array && array->size() > kMaxEntities) {
        return fail({.code = ErrorCode::limit_exceeded,
                     .message = std::format("a world holds at most {} entities", kMaxEntities),
                     .path = "entities"});
    }

    std::vector<EntityRecord> records;
    if (array) {
        records.reserve(array->size());
        for (std::size_t i = 0; i < array->size(); ++i) {
            records.push_back(read_record((*array)[i], index_path("entities", i), written, errors));
        }
    }
    if (written == 1) upgrade_sky(records);
    if (written < 3) keep_air(records);
    // Structural checks run even after field errors, so that one pass reports everything.
    auto world = World::from_records(records, next_id ? next_id->value : kMaxEntityId);
    if (!world) {
        // An unreadable ID was already reported while reading; do not report its path twice.
        for (Error& error : world.error()) {
            const bool seen = std::ranges::any_of(errors, [&](const Error& e) { return e.path == error.path; });
            if (!seen) add_error(errors, std::move(error));
        }
    }
    if (!errors.empty()) return fail(std::move(errors));
    return std::move(*world);
}

}  // namespace aether::scene
