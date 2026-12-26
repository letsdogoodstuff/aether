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

std::vector<bool> moves(const Model& model) {
    std::vector<bool> out(model.nodes.size());
    for (const SkinData& skin : model.skins)
        for (const std::uint32_t joint : skin.joints)
            if (joint < out.size()) out[joint] = true;
    for (const AnimationData& clip : model.animations)
        for (const AnimationChannel& channel : clip.channels)
            if (channel.node < out.size() && channel.path != ChannelPath::weights) out[channel.node] = true;
    return out;
}

std::vector<std::string> node_keys(const Model& model) {
    std::set<std::string> taken;
    std::vector<std::string> out;
    // Names that are used once stay as they are, whatever number another node would get.
    std::map<std::string, std::size_t> uses;
    for (const Node& node : model.nodes) ++uses[clean_name(node.name)];
    for (const auto& [name, count] : uses)
        if (count == 1 && !name.empty()) taken.insert(name);
    std::map<std::string, std::size_t> next;  // of each name: the number to try first
    for (std::size_t i = 0; i < model.nodes.size(); ++i) {
        std::string name = clean_name(model.nodes[i].name);
        if (!name.empty() && uses[name] == 1) {
            out.push_back(std::move(name));
            continue;
        }
        if (name.empty()) name = std::format("node{}", i);
        std::string key = name;
        std::size_t& n = next.try_emplace(name, 2).first->second;
        while (!taken.insert(key).second) key = std::format("{}_{}", name, n++);
        out.push_back(std::move(key));
    }
    return out;
}

Result<EntityId> instantiate(scene::World& world, const Model& model, std::string_view asset, std::string name,
                             EntityId parent) {
    std::vector<std::string> mesh_names;
    for (const MeshData& mesh : model.meshes) mesh_names.push_back(mesh.name);
    const std::vector<std::string> mesh_keys = sub_asset_keys(mesh_names);
    const std::vector<bool> moving = moves(model);
    const std::vector<std::string> keys = node_keys(model);
    const bool figure = !model.skins.empty(), animated = std::ranges::contains(moving, true);

    // Whether a node shows something, or carries something that does and does not move itself.
    std::vector<bool> shows(model.nodes.size());
    for (std::size_t i = model.nodes.size(); i-- > 0;) {
        const Node& node = model.nodes[i];
        shows[i] = shows[i] || node.mesh >= 0 || node.camera >= 0 || node.light >= 0;
        if (shows[i] && node.parent >= 0 && !moving[i] && !(node.mesh >= 0 && node.skin >= 0)) shows[static_cast<std::size_t>(node.parent)] = true;
    }

    std::vector<scene::ComponentValue> top{scene::Name{std::move(name)}, scene::Transform{}};
    if (animated) top.emplace_back(scene::Animator{});
    auto root = world.create(std::move(top), parent);
    if (!root) return std::unexpected(std::move(root.error()));
    std::vector<EntityId> created;
    std::vector<Mat4> places;  // of the nodes, in the model's space
    std::map<EntityId, std::set<std::string>> siblings;
    for (std::size_t i = 0; i < model.nodes.size(); ++i) {
        const Node& node = model.nodes[i];
        const auto above = static_cast<std::size_t>(node.parent);
        const Mat4 local = compose(node.local.position, node.local.rotation, node.local.scale);
        places.push_back(node.parent >= 0 ? places[above] * local : local);
        const bool skinned = figure && node.skin >= 0 && node.mesh >= 0, socket = moving[i] && !skinned;
        if (figure && !shows[i]) {  // most joints: nothing would be seen of them
            created.push_back({});
            continue;
        }
        EntityId under = !figure && node.parent >= 0 ? created[above] : *root;
        scene::Transform place = node.local;
        if (figure) {
            // Skinned meshes and sockets stand right below the root, since joints place them, and the rest where it was.
            if (!skinned && !socket && node.parent >= 0 && created[above]) under = created[above];
            else {
                const Parts parts = decompose(places[i]);
                place = {parts.translation, parts.rotation, parts.scale};
            }
        }

        std::string base = clean_name(node.name);
        if (base.empty()) base = std::format("node{}", i);
        std::string unique = base;
        for (std::size_t n = 2; !siblings[under].insert(unique).second; ++n) unique = std::format("{}_{}", base, n);

        std::vector<scene::ComponentValue> components{scene::Name{unique}, place};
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
        if (socket) components.emplace_back(scene::Socket{.joint = keys[i]});
        auto id = world.create(std::move(components), under);
        if (!id) {
            (void)world.destroy(*root);
            return std::unexpected(std::move(id.error()));
        }
        created.push_back(*id);
    }
    return *root;
}

std::vector<std::string> references_of(const scene::ComponentValue& value) {
    std::vector<std::string> out;
    const auto add = [&](const std::string& ref) {
        if (!ref.empty()) out.push_back(ref);
    };
    if (const auto* mesh = std::get_if<scene::MeshRenderer>(&value)) {
        add(mesh->mesh);
        add(mesh->material);
    } else if (const auto* material = std::get_if<scene::Material>(&value)) {
        add(material->base_color_texture);
        add(material->normal_texture);
        add(material->metallic_roughness_texture);
        add(material->emissive_texture);
    } else if (const auto* point = std::get_if<scene::PointLight>(&value)) {
        add(point->pattern);
    } else if (const auto* spot = std::get_if<scene::SpotLight>(&value)) {
        add(spot->pattern);
    } else if (const auto* sky = std::get_if<scene::SkyLight>(&value)) {
        add(sky->environment);
    } else if (const auto* animator = std::get_if<scene::Animator>(&value)) {
        add(animator->clip);
        for (std::size_t i = 0; scene::has_layers(*animator) && i < scene::kAnimatorLayers; ++i) {
            const scene::AnimatorLayer layer = scene::animator_layer(*animator, i);
            add(layer.clip);
            add(layer.reference);
        }
    } else if (const auto* collider = std::get_if<scene::Collider>(&value)) {
        if (collider->shape == scene::ColliderShape::mesh) add(collider->mesh);
    }
    return out;
}

std::vector<std::string> references_of(const scene::EntityRecord& record) {
    std::vector<std::string> out;
    for (const scene::ComponentValue& value : record.components)
        for (std::string& ref : references_of(value)) out.push_back(std::move(ref));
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
