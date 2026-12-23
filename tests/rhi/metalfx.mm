#include "metalfx.h"

#import <Metal/Metal.h>
#import <MetalFX/MetalFX.h>
#import <objc/runtime.h>

#include "support.h"

namespace test {

BrokenMetalFX::BrokenMetalFX() {
    @autoreleasepool {
        const id<MTLDevice> metal = MTLCreateSystemDefaultDevice();
        MTLFXTemporalScalerDescriptor* d = [MTLFXTemporalScalerDescriptor new];
        d.colorTextureFormat = d.outputTextureFormat = MTLPixelFormatRGBA16Float;
        d.depthTextureFormat = MTLPixelFormatR32Float;
        d.motionTextureFormat = MTLPixelFormatRG16Float;
        d.inputWidth = d.inputHeight = 64;
        d.outputWidth = d.outputHeight = 128;
        const id<MTL4FXTemporalScaler> scaler = [d newTemporalScalerWithDevice:metal compiler:[metal newCompilerWithDescriptor:[MTL4CompilerDescriptor new] error:nil]];
        REQUIRE((scaler != nil));
        const Method method = class_getInstanceMethod(object_getClass(scaler), @selector(encodeToCommandBuffer:));
        REQUIRE((method != nullptr));
        method_ = method;
        original_ = reinterpret_cast<void*>(method_setImplementation(method, imp_implementationWithBlock(^(id, id<MTL4CommandBuffer> buffer) {
            (void)[buffer computeCommandEncoder];
            [NSException raise:NSInvalidArgumentException format:@"broken for a test"];
        })));
    }
}

BrokenMetalFX::~BrokenMetalFX() { method_setImplementation(static_cast<Method>(method_), reinterpret_cast<IMP>(original_)); }

}  // namespace test
