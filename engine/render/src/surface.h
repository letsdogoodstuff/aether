#pragma once

#include "aether/render/material.h"
#include "aether/scene/components.h"

namespace aether::render {

// Settles what alpha does, once the base colour and its texture are set. A surface that is masked away gets opacity 0.
inline void set_alpha(SurfaceMaterial& m, scene::AlphaMode mode, float cutoff) {
    const bool textured = static_cast<bool>(m.textures[SurfaceMaterial::base]);
    switch (mode) {
        case scene::AlphaMode::opaque: m.opacity = 1; break;
        case scene::AlphaMode::blend: m.reads_alpha = textured; break;
        case scene::AlphaMode::mask:
            if (textured) {
                m.reads_alpha = true;
                m.alpha_cutoff = cutoff;
            } else {
                m.opacity = m.opacity >= cutoff ? 1.0f : 0.0f;
            }
            break;
    }
}

}  // namespace aether::render
