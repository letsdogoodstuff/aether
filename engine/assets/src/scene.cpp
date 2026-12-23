#include "aether/assets/scene.h"

#include <algorithm>
#include <format>
#include <map>
#include <set>

namespace aether::assets {
namespace {

// A valid Name value: at most 200 bytes (room for a suffix), no '/', '#' or control characters.
std::string clean_name(std::string_view in) {
    std::size_t end = std::min<std::size_t>(in.size(), 200);
    while (end > 0 && end < in.size() && (static_cast<unsigned char>(in[end]) & 0xC0) == 0x80) --end;
    std::string out(in.substr(0, end));
    for (char& c : out) {
        const auto byte = static_cast<unsigned char>(c);
        if (byte < 0x20 || byte == 0x7F || c == '/' || c == '#') c = '_';
    }
    if (out == "." || out == "..") out = "_";
    return out;
}

}  // namespace

std::vector<std::string> sub_asset_keys(const std::vector<std::string>& names) {
    std::map<std::string, std::size_t> uses;
    for (const std::string& name : names) ++uses[clean_name(name)];
    std::vector<std::string> out;
    out.reserve(names.size());
    for (std::size_t i = 0; i < names.size(); ++i) {
        std::string name = clean_name(names[i]);
        // A name of digits could be confused with another item's index.
        const bool usable = !name.empty() && uses[name] == 1 &&
                            !std::ranges::all_of(name, [](char c) { return c >= '0' && c <= '9'; });
        out.push_back(usable ? std::move(name) : std::to_string(i));
    }
    return out;
}

Result<EntityId> instantiate(scene::World& world, const Model& model, std::string_view asset, std::string name,
                             EntityId parent) {
    std::vector<std::string> mesh_names;
    for (const MeshData& mesh : model.meshes) mesh_names.push_back(mesh.name);
    const std::vector<std::string> mesh_keys = sub_asset_keys(mesh_names);

    auto root = world.create({scene::Name{std::move(name)}, scene::Transform{}}, parent);
    if (!root) return std::unexpected(std::move(root.error()));
    std::vector<EntityId> created;
    std::map<std::int32_t, std::set<std::string>> siblings;
    for (std::size_t i = 0; i < model.nodes.size(); ++i) {
        const Node& node = model.nodes[i];
        std::string base = clean_name(node.name);
        if (base.empty()) base = std::format("node{}", i);
        std::string unique = base;
        for (std::size_t n = 2; !siblings[node.parent].insert(unique).second; ++n) unique = std::format("{}_{}", base, n);

        std::vector<scene::ComponentValue> components{scene::Name{unique}, node.local};
        if (node.mesh >= 0 && static_cast<std::size_t>(node.mesh) < model.meshes.size()) {
            components.emplace_back(scene::MeshRenderer{
                .mesh = std::format("{}#mesh/{}", asset, mesh_keys[static_cast<std::size_t>(node.mesh)])});
        }
        if (node.camera >= 0 && static_cast<std::size_t>(node.camera) < model.cameras.size()) {
            components.emplace_back(model.cameras[static_cast<std::size_t>(node.camera)].camera);
        }
        if (node.light >= 0 && static_cast<std::size_t>(node.light) < model.lights.size()) {
            std::visit([&](const auto& light) { components.emplace_back(light); },
                       model.lights[static_cast<std::size_t>(node.light)].light);
        }
        const EntityId above = node.parent >= 0 && static_cast<std::size_t>(node.parent) < created.size()
                                   ? created[static_cast<std::size_t>(node.parent)]
                                   : *root;
        auto id = world.create(std::move(components), above);
        if (!id) {
            (void)world.destroy(*root);
            return std::unexpected(std::move(id.error()));
        }
        created.push_back(*id);
    }
    return *root;
}

std::vector<std::string> references_of(const scene::EntityRecord& record) {
    std::vector<std::string> out;
    const auto add = [&](const std::string& ref) {
        if (!ref.empty()) out.push_back(ref);
    };
    for (const scene::ComponentValue& value : record.components) {
        if (const auto* mesh = std::get_if<scene::MeshRenderer>(&value)) {
            add(mesh->mesh);
            add(mesh->material);
        } else if (const auto* material = std::get_if<scene::Material>(&value)) {
            add(material->base_color_texture);
            add(material->normal_texture);
            add(material->metallic_roughness_texture);
            add(material->emissive_texture);
        } else if (const auto* sky = std::get_if<scene::SkyLight>(&value)) {
            add(sky->environment);
        }
    }
    return out;
}

std::vector<std::string> asset_references(const scene::Snapshot& snapshot) {
    std::set<std::string> found;
    for (const auto& record : snapshot.records()) {
        for (std::string& ref : references_of(*record)) found.insert(std::move(ref));
    }
    return {found.begin(), found.end()};
}

}  // namespace aether::assets
