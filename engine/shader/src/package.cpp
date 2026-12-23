#include "aether/shader/package.h"

#include <format>

#include "aether/core/json.h"
#include "aether/platform/files.h"
#include "hash.h"

namespace aether::shader {
namespace {

// "AETHERSHADER 1\n", one line of JSON, the code. The hash catches files cut short or damaged.
constexpr std::string_view kMagic = "AETHERSHADER 1\n";

std::unexpected<Errors> bad(std::string_view what) {
    return fail(ErrorCode::invalid_value, std::format("not a usable shader package: {}", what));
}

const std::string* text(const Json& json, std::string_view key) {
    const Json* v = json.find(key);
    return v != nullptr ? v->as_string() : nullptr;
}
std::optional<std::uint32_t> number(const Json& json, std::string_view key) {
    const Json* v = json.find(key);
    const auto n = v != nullptr ? v->as_uint() : std::nullopt;
    return n && *n <= 0xFFFFFFFFu ? std::optional(static_cast<std::uint32_t>(*n)) : std::nullopt;
}
template <class E>
std::optional<E> parse(const Json& json, std::string_view key, E count) {
    const std::string* name = text(json, key);
    for (int i = 0; name != nullptr && i < static_cast<int>(count); ++i)
        if (to_string(static_cast<E>(i)) == *name) return static_cast<E>(i);
    return std::nullopt;
}
const Json::Array& list(const Json& json, std::string_view key) {
    static const Json::Array none;
    const Json* v = json.find(key);
    return v != nullptr && v->as_array() != nullptr ? *v->as_array() : none;
}

}  // namespace

std::string write_package(const rhi::ShaderProgram& program) {
    Json entries = Json::make_array(), bindings = Json::make_array();
    for (const auto& e : program.entry_points)
        entries.push(Json(Json::Object{{"name", e.name}, {"stage", to_string(e.stage)},
                                       {"group_size", Json(Json::Array{e.group_size[0], e.group_size[1], e.group_size[2]})}}));
    for (const auto& b : program.bindings) {
        Json fields = Json::make_array();
        for (const auto& f : b.fields)
            fields.push(Json(Json::Object{{"name", f.name}, {"type", f.type}, {"offset", f.offset}, {"size", f.size}}));
        bindings.push(Json(Json::Object{{"name", b.name}, {"kind", to_string(b.kind)}, {"native_index", b.native_index}, {"size", b.size}, {"fields", fields}}));
    }
    const Json header(Json::Object{{"name", program.name}, {"format", to_string(program.format)}, {"entry_points", entries},
                                   {"bindings", bindings}, {"code_size", program.code.size()}, {"code_hash", sha256_hex(program.code)}});
    return std::string(kMagic) + write_json(header) + "\n" + program.code;
}

Result<rhi::ShaderProgram> read_package(std::string_view bytes) {
    if (!bytes.starts_with(kMagic)) return bad("wrong signature or version");
    bytes.remove_prefix(kMagic.size());
    const std::size_t end = bytes.find('\n');
    if (end == std::string_view::npos) return bad("no header");
    const auto header = parse_json(bytes.substr(0, end));
    if (!header) return bad("damaged header");
    rhi::ShaderProgram program;
    program.code = bytes.substr(end + 1);
    const std::string *name = text(*header, "name"), *hash = text(*header, "code_hash"), *format = text(*header, "format");
    if (name == nullptr || hash == nullptr || format == nullptr) return bad("incomplete header");
    if (*hash != sha256_hex(program.code)) return bad("the code does not match its hash");
    program.name = *name;
    if (*format != "msl" && *format != "metallib") return bad("unknown code format");
    program.format = *format == "msl" ? rhi::ShaderFormat::msl : rhi::ShaderFormat::metallib;
    for (const Json& e : list(*header, "entry_points")) {
        const std::string* entry = text(e, "name");
        const auto stage = parse(e, "stage", rhi::ShaderStage::count);
        const Json::Array& size = list(e, "group_size");
        if (entry == nullptr || !stage || size.size() != 3) return bad("damaged entry point");
        rhi::ShaderEntryPoint out{.name = *entry, .stage = *stage};
        for (std::size_t i = 0; i < 3; ++i) out.group_size[i] = static_cast<std::uint32_t>(size[i].as_uint().value_or(1));
        program.entry_points.push_back(std::move(out));
    }
    for (const Json& b : list(*header, "bindings")) {
        const std::string* binding = text(b, "name");
        const auto kind = parse(b, "kind", rhi::BindingKind::count);
        const auto index = number(b, "native_index"), size = number(b, "size");
        if (binding == nullptr || !kind || !index || !size) return bad("damaged binding");
        rhi::ShaderBinding out{.name = *binding, .kind = *kind, .native_index = *index, .size = *size};
        for (const Json& f : list(b, "fields")) {
            const std::string *field = text(f, "name"), *type = text(f, "type");
            const auto offset = number(f, "offset"), bytes_used = number(f, "size");
            if (field == nullptr || type == nullptr || !offset || !bytes_used) return bad("damaged field");
            out.fields.push_back({*field, *type, *offset, *bytes_used});
        }
        program.bindings.push_back(std::move(out));
    }
    return program;
}

Result<rhi::ShaderProgram> load_package(const std::filesystem::path& path) {
    const auto bytes = platform::read_file(path);
    if (!bytes) return std::unexpected(bytes.error());
    auto program = read_package(*bytes);
    if (!program) program.error().front().path = path.string();
    return program;
}

}  // namespace aether::shader
