#pragma once

// A projection does not have mesh motion vectors. Check its pose and edits
// on the main thread without repeating the script's mask/union work for
// hundreds of unchanged contact marks. No Godot object is held or modified.
#include <cstdint>
#include <vector>
#include <godot_cpp/classes/decal.hpp>
#include <godot_cpp/classes/texture2d.hpp>
#include <godot_cpp/variant/packed_int64_array.hpp>

namespace {
class DecalWatch {
    struct Item {
        std::int64_t key;
        std::uint32_t layers, cull;
        bool visible, emits;
        godot::Transform3D transform;
        godot::Vector3 size;
        godot::Color tint;
        float mix, energy;
        static Item read(std::int64_t key, const godot::Decal& mark) {
            return {key, mark.get_layer_mask(), mark.get_cull_mask(), mark.is_visible_in_tree(),
                    mark.get_texture(godot::Decal::TEXTURE_EMISSION).is_valid(), mark.get_global_transform(),
                    mark.get_size(), mark.get_modulate(), mark.get_albedo_mix(), mark.get_emission_energy()};
        }
    };
    std::vector<Item> watched;
    static godot::Decal* decal(std::int64_t key) {
        return godot::Object::cast_to<godot::Decal>(godot::ObjectDB::get_instance(static_cast<std::uint64_t>(key)));
    }

public:
    // Called after Godot's cull masks have been normalized by the view.
    bool remember(const godot::PackedInt64Array& keys) {
        watched.clear();
        watched.reserve(static_cast<std::size_t>(keys.size()));
        for (std::int64_t i = 0; i < keys.size(); ++i) {
            const auto* mark = decal(keys[i]);
            if (!mark) return false;
            watched.push_back(Item::read(keys[i], *mark));
        }
        return true;
    }

    // 0 asks for a complete mask union. Otherwise only local pose or paint
    // changed. Feed those items to the original visibility and history rules.
    godot::PackedInt64Array moved() {
        godot::PackedInt64Array edits;
        for (auto& prev : watched) {
            const auto* mark = decal(prev.key);
            if (!mark) return all();
            const Item next = Item::read(prev.key, *mark);
            if (prev.layers != next.layers || prev.cull != next.cull || prev.visible != next.visible || prev.emits != next.emits)
                return all();
            if (prev.transform == next.transform && prev.size == next.size && prev.tint == next.tint &&
                prev.mix == next.mix && prev.energy == next.energy) continue;
            edits.push_back(prev.key);
            prev = next;
        }
        return edits;
    }

private:
    static godot::PackedInt64Array all() {
        godot::PackedInt64Array result;
        result.push_back(0);
        return result;
    }
};
}  // namespace
