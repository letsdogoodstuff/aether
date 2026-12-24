#pragma once

#include "aether/render/material.h"
#include "aether/scene/components.h"

namespace aether::render {

// Settles what alpha does, once the base colour and its texture are set. A surface that is masked away gets opacity 0.
inline void set_alpha(SurfaceMaterial& m, scene::AlphaMode mode, float cutoff) {
    const bool textured = static_cast<bool>(m.textures[SurfaceMaterial::base]);
    switch (mode) {
        case scene::AlphaMode::opaque: m.opacity = 1; break;
        case scene::AlphaMode::blend: m.reads_alpha = textured, m.blends = true; break;
        case scene::AlphaMode::mask:
            m.mask_at = cutoff, m.mask_opacity = m.opacity;
            if (textured) {
                m.reads_alpha = true;
                m.alpha_cutoff = cutoff;
            } else {
                m.opacity = m.opacity >= cutoff ? 1.0f : 0.0f;
            }
            break;
    }
}

// The same for a surface of a mesh whose vertex colours have alpha, which then counts like that of a texture.
inline void read_vertex_alpha(SurfaceMaterial& m) {
    if (m.mask_at >= 0) m.opacity = m.mask_opacity, m.alpha_cutoff = m.mask_at, m.reads_alpha = true;
    else if (m.blends) m.reads_alpha = true;
}

}  // namespace aether::render
