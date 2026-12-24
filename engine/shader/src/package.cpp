#include "aether/shader/package.h"

#include <format>

#include "aether/core/json.h"
#include "aether/platform/files.h"
#include "hash.h"

namespace aether::shader {
namespace {

// "AETHERSHADER 3\n", the hash of all that follows its line, one line of JSON, the code. The hash catches files that were
// cut short or damaged, wherever that is.
constexpr std::string_view kMagic = "AETHERSHADER 3\n";
constexpr std::size_t kHashSize = 64;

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
    // What only dxil has is left out where it is not there.
    for (const auto& e : program.entry_points) {
        Json entry(Json::Object{{"name", e.name}, {"stage", to_string(e.stage)}, {"group_size", Json(Json::Array{e.group_size[0], e.group_size[1], e.group_size[2]})}});
        if (e.code_size != 0) entry.set("code", Json(Json::Array{e.code_offset, e.code_size}));
        entries.push(std::move(entry));
    }
    for (const auto& b : program.bindings) {
        Json fields = Json::make_array();
        for (const auto& f : b.fields)
        {
            Json layout = Json::make_array();
            for (const auto& s : f.layout) layout.push(s.offset).push(s.size).push(s.count);
            Json field(Json::Object{{"name", f.name}, {"type", f.type}, {"offset", f.offset}, {"size", f.size}, {"layout", layout}});
            Json native = Json::make_array();
            for (const auto& p : f.native) native.push(static_cast<std::uint32_t>(p.kind)).push(p.writable ? 1u : 0u).push(p.offset).push(p.place).push(p.size);
            if (!f.native.empty()) field.set("native", std::move(native));
            fields.push(std::move(field));
        }
        Json binding(Json::Object{{"name", b.name}, {"kind", to_string(b.kind)}, {"native_index", b.native_index}, {"size", b.size}, {"fields", fields}});
        if (b.native_space != 0) binding.set("native_space", b.native_space);
        if (b.native_size != 0) binding.set("native_size", b.native_size);
        if (b.writable) binding.set("writable", true);
        bindings.push(std::move(binding));
    }
    const Json header(Json::Object{{"name", program.name}, {"format", to_string(program.format)}, {"entry_points", entries},
                                   {"bindings", bindings}});
    const std::string content = write_json(header) + "\n" + program.code;
    return std::string(kMagic) + sha256_hex(content) + "\n" + content;
}

Result<rhi::ShaderProgram> read_package(std::string_view bytes) {
    if (!bytes.starts_with(kMagic)) return bad("wrong signature or version");
    bytes.remove_prefix(kMagic.size());
    if (bytes.size() <= kHashSize || bytes[kHashSize] != '\n') return bad("no hash");
    const std::string_view hash = bytes.substr(0, kHashSize);
    bytes.remove_prefix(kHashSize + 1);
    if (hash != sha256_hex(bytes)) return bad("the contents do not match their hash");
    const std::size_t end = bytes.find('\n');
    if (end == std::string_view::npos) return bad("no header");
    const auto header = parse_json(bytes.substr(0, end));
    if (!header) return bad("damaged header");
    rhi::ShaderProgram program;
    program.code = bytes.substr(end + 1);
    const std::string *name = text(*header, "name"), *format = text(*header, "format");
    if (name == nullptr || format == nullptr) return bad("incomplete header");
    program.name = *name;
    const auto known = parse(*header, "format", rhi::ShaderFormat::count);
    if (!known) return bad("unknown code format");
    program.format = *known;
    for (const Json& e : list(*header, "entry_points")) {
        const std::string* entry = text(e, "name");
        const auto stage = parse(e, "stage", rhi::ShaderStage::count);
        const Json::Array& size = list(e, "group_size");
        if (entry == nullptr || !stage || size.size() != 3) return bad("damaged entry point");
        rhi::ShaderEntryPoint out{.name = *entry, .stage = *stage};
        for (std::size_t i = 0; i < 3; ++i) out.group_size[i] = static_cast<std::uint32_t>(size[i].as_uint().value_or(1));
        if (const Json::Array& code = list(e, "code"); code.size() == 2) {
            const std::uint64_t at = code[0].as_uint().value_or(~0ull), bytes_of_it = code[1].as_uint().value_or(0);
            if (at > program.code.size() || bytes_of_it > program.code.size() - at) return bad("damaged entry point");
            out.code_offset = static_cast<std::uint32_t>(at), out.code_size = static_cast<std::uint32_t>(bytes_of_it);
        }
        if ((program.format == rhi::ShaderFormat::dxil) != (out.code_size != 0)) return bad("damaged entry point");
        program.entry_points.push_back(std::move(out));
    }
    for (const Json& b : list(*header, "bindings")) {
        const std::string* binding = text(b, "name");
        const auto kind = parse(b, "kind", rhi::BindingKind::count);
        const auto index = number(b, "native_index"), size = number(b, "size");
        if (binding == nullptr || !kind || !index || !size) return bad("damaged binding");
        rhi::ShaderBinding out{.name = *binding, .kind = *kind, .native_index = *index, .size = *size, .native_space = number(b, "native_space").value_or(0), .native_size = number(b, "native_size").value_or(0),
                               .writable = b.find("writable") != nullptr};
        for (const Json& f : list(b, "fields")) {
            const std::string *field = text(f, "name"), *type = text(f, "type");
            const auto offset = number(f, "offset"), bytes_used = number(f, "size");
            if (field == nullptr || type == nullptr || !offset || !bytes_used) return bad("damaged field");
            rhi::ShaderField& last = out.fields.emplace_back(rhi::ShaderField{*field, *type, *offset, *bytes_used});
            const Json::Array& layout = list(f, "layout");
            if (layout.size() % 3 != 0) return bad("damaged field");
            for (std::size_t i = 0; i < layout.size(); i += 3) {
                const auto value = [&](std::size_t n) { return static_cast<std::uint32_t>(layout[i + n].as_uint().value_or(0)); };
                last.layout.push_back({value(0), value(1), value(2)});
            }
            const Json::Array& native = list(f, "native");
            if (native.size() % 5 != 0) return bad("damaged field");
            for (std::size_t i = 0; i < native.size(); i += 5) {
                const auto value = [&](std::size_t n) { return static_cast<std::uint32_t>(native[i + n].as_uint().value_or(~0u)); };
                if (value(0) >= static_cast<std::uint32_t>(rhi::NativeKind::count) || value(1) > 1) return bad("damaged field");
                last.native.push_back({static_cast<rhi::NativeKind>(value(0)), value(1) == 1, value(2), value(3), value(4)});
            }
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
