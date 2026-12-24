#pragma once

namespace test {

// While it lives, every MetalFX temporal scaler opens an encoder in the command buffer it is given and then throws, as
// MetalFX of macOS 26.6.1 did under API validation while the GPU was being traced.
class BrokenMetalFX {
public:
#ifdef __APPLE__
    BrokenMetalFX();
    ~BrokenMetalFX();
#else  // there is none to break
    BrokenMetalFX() {}
    ~BrokenMetalFX() {}
#endif
    BrokenMetalFX(const BrokenMetalFX&) = delete;
    BrokenMetalFX& operator=(const BrokenMetalFX&) = delete;

#ifdef __APPLE__
private:
    void* method_ = nullptr;
    void* original_ = nullptr;
#endif
};

}  // namespace test
