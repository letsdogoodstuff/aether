#pragma once

#ifdef __APPLE__
#include <objc/runtime.h>

#include <cstdint>
#endif

namespace test {

// While the GPU is being traced, MetalFX (macOS 26.6.1) asks its encoder for this number. The encoder of Metal's validation
// layer does not have it, so every upscale would fail, on a machine where tracing happens to be on. Only the tests add it,
// and only if it is missing: the engine reports the failure instead. The class exists only under MTL_DEBUG_LAYER, and other systems
// have nothing to add.
inline void complete_validation_layer() {
#ifdef __APPLE__
    const Class encoder = objc_getClass("MTL4DebugComputeCommandEncoder");
    const SEL asked = sel_registerName("globalTraceObjectID");
    if (encoder == nullptr || class_getInstanceMethod(encoder, asked) != nullptr) return;
    class_addMethod(encoder, asked, reinterpret_cast<IMP>(+[](id self, SEL) { return reinterpret_cast<std::uint64_t>(self); }), "Q@:");
#endif
}

}  // namespace test
