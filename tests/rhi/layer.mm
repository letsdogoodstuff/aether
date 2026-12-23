#import <QuartzCore/CAMetalLayer.h>

#include "layer.h"

namespace test {
std::shared_ptr<void> make_layer() {
    return {const_cast<void*>(CFBridgingRetain([CAMetalLayer layer])), [](void* p) { CFRelease(p); }};
}
}  // namespace test
